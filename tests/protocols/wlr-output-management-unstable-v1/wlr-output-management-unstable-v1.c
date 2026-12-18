// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "client-connection.h"
#include "server-bridge-api.h"
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "wlr-output-management-unstable-v1.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void output_management_read_server_state(void *data);
extern void output_management_drive_fault_frame(void *data);
extern void output_management_add_outputs(void *data);
extern void output_management_set_faults(void *data);
extern void output_management_pause_frames(void *data);
extern void output_management_resume_frames(void *data);
extern void output_management_unplug_second(void *data);
extern void output_management_switch_session(void *data);
extern void output_management_restore_session(void *data);

struct output_events {
    struct zwlr_output_head_v1 *head;
    struct zwlr_output_head_v1 *second_head;
    struct zwlr_output_head_v1 *extra_heads[OUTPUT_MANAGEMENT_MAX_EXTRA_HEADS];
    int output_count;
    struct zwlr_output_mode_v1 *mode;
    uint32_t serial;
    int manager_done_count;
    int manager_finished_count;
    int head_name_count;
    int head_description_count;
    int head_enabled_count;
    int head_current_mode_count;
    int head_position_count;
    int head_transform_count;
    int head_scale_count;
    int head_adaptive_sync_count;
    int second_head_finished_count;
    int mode_size_count;
    int mode_refresh_count;
    int mode_preferred_count;
    int configuration_succeeded_count;
    int configuration_failed_count;
    int configuration_cancelled_count;
    int position_x;
    int position_y;
};

static const struct zwlr_output_mode_v1_listener mode_listener;

static void head_name(void *data, struct zwlr_output_head_v1 *head, const char *name)
{
    struct output_events *events = data;
    ++events->head_name_count;
    int index = 0;
    if (sscanf(name, "HEADLESS-%d", &index) != 1)
        return;
    if (index == 1)
        events->head = head;
    else if (index == events->output_count)
        events->second_head = head;
    else if (index > 1 && index < events->output_count)
        events->extra_heads[index - 2] = head;
}

static void head_description(void *data, struct zwlr_output_head_v1 *head, const char *description)
{
    (void)head;
    (void)description;
    ((struct output_events *)data)->head_description_count++;
}

static void head_physical_size(void *data, struct zwlr_output_head_v1 *head, int32_t width, int32_t height)
{
    (void)data;
    (void)head;
    (void)width;
    (void)height;
}

static void head_mode(void *data, struct zwlr_output_head_v1 *head, struct zwlr_output_mode_v1 *mode)
{
    (void)head;
    struct output_events *events = data;
    events->mode = mode;
    zwlr_output_mode_v1_add_listener(mode, &mode_listener, events);
}

static void head_enabled(void *data, struct zwlr_output_head_v1 *head, int32_t enabled)
{
    (void)head;
    (void)enabled;
    ((struct output_events *)data)->head_enabled_count++;
}

static void head_current_mode(void *data, struct zwlr_output_head_v1 *head, struct zwlr_output_mode_v1 *mode)
{
    (void)head;
    (void)mode;
    ((struct output_events *)data)->head_current_mode_count++;
}

static void head_position(void *data, struct zwlr_output_head_v1 *head, int32_t x, int32_t y)
{
    (void)head;
    struct output_events *events = data;
    events->position_x = x;
    events->position_y = y;
    events->head_position_count++;
}

static void head_transform(void *data, struct zwlr_output_head_v1 *head, int32_t transform)
{
    (void)head;
    (void)transform;
    ((struct output_events *)data)->head_transform_count++;
}

static void head_scale(void *data, struct zwlr_output_head_v1 *head, wl_fixed_t scale)
{
    (void)head;
    (void)scale;
    ((struct output_events *)data)->head_scale_count++;
}

static void head_finished(void *data, struct zwlr_output_head_v1 *head)
{
    struct output_events *events = data;
    if (head == events->second_head)
        events->second_head_finished_count++;
}

static void head_make(void *data, struct zwlr_output_head_v1 *head, const char *make)
{
    (void)data;
    (void)head;
    (void)make;
}

static void head_model(void *data, struct zwlr_output_head_v1 *head, const char *model)
{
    (void)data;
    (void)head;
    (void)model;
}

static void head_serial_number(void *data, struct zwlr_output_head_v1 *head, const char *serial_number)
{
    (void)data;
    (void)head;
    (void)serial_number;
}

static void head_adaptive_sync(void *data, struct zwlr_output_head_v1 *head, uint32_t state)
{
    (void)head;
    (void)state;
    ((struct output_events *)data)->head_adaptive_sync_count++;
}

static const struct zwlr_output_head_v1_listener head_listener = {
    .name = head_name,
    .description = head_description,
    .physical_size = head_physical_size,
    .mode = head_mode,
    .enabled = head_enabled,
    .current_mode = head_current_mode,
    .position = head_position,
    .transform = head_transform,
    .scale = head_scale,
    .finished = head_finished,
    .make = head_make,
    .model = head_model,
    .serial_number = head_serial_number,
    .adaptive_sync = head_adaptive_sync,
};

static void mode_size(void *data, struct zwlr_output_mode_v1 *mode, int32_t width, int32_t height)
{
    (void)mode;
    (void)width;
    (void)height;
    ((struct output_events *)data)->mode_size_count++;
}

static void mode_refresh(void *data, struct zwlr_output_mode_v1 *mode, int32_t refresh)
{
    (void)mode;
    (void)refresh;
    ((struct output_events *)data)->mode_refresh_count++;
}

static void mode_preferred(void *data, struct zwlr_output_mode_v1 *mode)
{
    (void)mode;
    ((struct output_events *)data)->mode_preferred_count++;
}

static void mode_finished(void *data, struct zwlr_output_mode_v1 *mode)
{
    (void)data;
    (void)mode;
}

static const struct zwlr_output_mode_v1_listener mode_listener = {
    .size = mode_size,
    .refresh = mode_refresh,
    .preferred = mode_preferred,
    .finished = mode_finished,
};

static void manager_head(void *data, struct zwlr_output_manager_v1 *manager,
                         struct zwlr_output_head_v1 *head)
{
    (void)manager;
    zwlr_output_head_v1_add_listener(head, &head_listener, data);
}

static void manager_done(void *data, struct zwlr_output_manager_v1 *manager, uint32_t serial)
{
    (void)manager;
    struct output_events *events = data;
    events->serial = serial;
    events->manager_done_count++;
}

static void manager_finished(void *data, struct zwlr_output_manager_v1 *manager)
{
    (void)manager;
    ((struct output_events *)data)->manager_finished_count++;
}

static const struct zwlr_output_manager_v1_listener manager_listener = {
    .head = manager_head,
    .done = manager_done,
    .finished = manager_finished,
};

static void configuration_succeeded(void *data, struct zwlr_output_configuration_v1 *configuration)
{
    (void)configuration;
    ((struct output_events *)data)->configuration_succeeded_count++;
}

static void configuration_failed(void *data, struct zwlr_output_configuration_v1 *configuration)
{
    (void)configuration;
    ((struct output_events *)data)->configuration_failed_count++;
}

static void configuration_cancelled(void *data, struct zwlr_output_configuration_v1 *configuration)
{
    (void)configuration;
    ((struct output_events *)data)->configuration_cancelled_count++;
}

static const struct zwlr_output_configuration_v1_listener configuration_listener = {
    .succeeded = configuration_succeeded,
    .failed = configuration_failed,
    .cancelled = configuration_cancelled,
};

static int read_server_state(struct output_management_server_state *state)
{
    memset(state, 0, sizeof(*state));
    return invoke_on_server_thread(output_management_read_server_state, state);
}

static struct zwlr_output_configuration_v1 *create_enabled_configuration(
    struct zwlr_output_manager_v1 *manager, struct output_events *events, int x, int y,
    int32_t transform, wl_fixed_t scale)
{
    struct zwlr_output_configuration_v1 *configuration =
        zwlr_output_manager_v1_create_configuration(manager, events->serial);
    if (!configuration)
        return NULL;

    zwlr_output_configuration_v1_add_listener(configuration, &configuration_listener, events);
    struct zwlr_output_configuration_head_v1 *head =
        zwlr_output_configuration_v1_enable_head(configuration, events->head);
    if (!head) {
        zwlr_output_configuration_v1_destroy(configuration);
        return NULL;
    }

    /* The headless backend has no advertised fixed mode. Use its real 1920x1080 custom mode. */
    zwlr_output_configuration_head_v1_set_custom_mode(head, 1920, 1080, 0);
    zwlr_output_configuration_head_v1_set_position(head, x, y);
    zwlr_output_configuration_head_v1_set_transform(head, transform);
    zwlr_output_configuration_head_v1_set_scale(head, scale);
    zwlr_output_configuration_head_v1_set_adaptive_sync(
        head, ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_DISABLED);
    return configuration;
}

enum active_heads {
    FIRST_ONLY = 1,
    SECOND_ONLY = 2,
    ALL_HEADS = FIRST_ONLY | SECOND_ONLY,
};

static struct zwlr_output_configuration_v1 *create_multi_configuration(
    struct zwlr_output_manager_v1 *manager, struct output_events *events,
    enum active_heads enabled, int alternate_mode)
{
    struct zwlr_output_configuration_v1 *configuration =
        zwlr_output_manager_v1_create_configuration(manager, events->serial);
    if (!configuration)
        return NULL;
    zwlr_output_configuration_v1_add_listener(configuration, &configuration_listener, events);

    if (enabled & FIRST_ONLY) {
        struct zwlr_output_configuration_head_v1 *first =
            zwlr_output_configuration_v1_enable_head(configuration, events->head);
        if (!first)
            goto failed;
        zwlr_output_configuration_head_v1_set_custom_mode(first, alternate_mode ? 1520 : 1600, 900, 60000);
        zwlr_output_configuration_head_v1_set_position(first, alternate_mode ? -430 : -320, 0);
        zwlr_output_configuration_head_v1_set_transform(first, alternate_mode
                                                        ? WL_OUTPUT_TRANSFORM_180 : WL_OUTPUT_TRANSFORM_90);
        zwlr_output_configuration_head_v1_set_scale(first, wl_fixed_from_double(alternate_mode ? 1.75 : 1.25));
    } else {
        zwlr_output_configuration_v1_disable_head(configuration, events->head);
    }
    for (int i = 0; i < events->output_count - 2; ++i) {
        struct zwlr_output_head_v1 *head = events->extra_heads[i];
        if (!head)
            goto failed;
        if (enabled != ALL_HEADS) {
            zwlr_output_configuration_v1_disable_head(configuration, head);
            continue;
        }
        struct zwlr_output_configuration_head_v1 *extra =
            zwlr_output_configuration_v1_enable_head(configuration, head);
        if (!extra)
            goto failed;
        zwlr_output_configuration_head_v1_set_custom_mode(
            extra, (alternate_mode ? 1100 : 1024) + 64 * i, 640, 75000 + 25000 * i);
        zwlr_output_configuration_head_v1_set_position(extra, 1820 + 1040 * i, alternate_mode ? -80 : 40);
        zwlr_output_configuration_head_v1_set_transform(
            extra, alternate_mode ? WL_OUTPUT_TRANSFORM_270 : WL_OUTPUT_TRANSFORM_180);
        zwlr_output_configuration_head_v1_set_scale(extra, wl_fixed_from_double(alternate_mode ? 1.5 : 1.25));
    }
    if (enabled & SECOND_ONLY) {
        struct zwlr_output_configuration_head_v1 *second =
            zwlr_output_configuration_v1_enable_head(configuration, events->second_head);
        if (!second)
            goto failed;
        zwlr_output_configuration_head_v1_set_custom_mode(second, alternate_mode ? 1100 : 1280, 720, 144000);
        zwlr_output_configuration_head_v1_set_position(second, 960, 0);
        zwlr_output_configuration_head_v1_set_transform(second, alternate_mode
                                                         ? WL_OUTPUT_TRANSFORM_270 : WL_OUTPUT_TRANSFORM_NORMAL);
        zwlr_output_configuration_head_v1_set_scale(second, wl_fixed_from_double(alternate_mode ? 1.75 : 1.5));
    } else {
        zwlr_output_configuration_v1_disable_head(configuration, events->second_head);
    }
    return configuration;

failed:
    zwlr_output_configuration_v1_destroy(configuration);
    return NULL;
}

static int submit_configuration(struct client_connection *connection,
                                struct zwlr_output_configuration_v1 *configuration,
                                struct output_events *events, int test_only, int expect_success)
{
    const int succeeded = events->configuration_succeeded_count;
    const int failed = events->configuration_failed_count;
    if (!configuration)
        return 0;
    if (test_only)
        zwlr_output_configuration_v1_test(configuration);
    else
        zwlr_output_configuration_v1_apply(configuration);

    int ok = wl_display_roundtrip(connection->display) >= 0
        && (test_only || invoke_on_server_thread(output_management_drive_fault_frame, NULL));
    while (ok && events->configuration_succeeded_count == succeeded
           && events->configuration_failed_count == failed && !events->configuration_cancelled_count)
        ok = wl_display_dispatch(connection->display) >= 0;
    zwlr_output_configuration_v1_destroy(configuration);
    return ok && wl_display_roundtrip(connection->display) >= 0
        && events->configuration_succeeded_count == succeeded + expect_success
        && events->configuration_failed_count == failed + !expect_success
        && events->configuration_cancelled_count == 0;
}

static int request_multi_configuration(struct client_connection *connection,
                                       struct zwlr_output_manager_v1 *manager,
                                       struct output_events *events, enum active_heads enabled,
                                       int alternate_mode, int test_only, int expect_success)
{
    struct zwlr_output_configuration_v1 *configuration =
        create_multi_configuration(manager, events, enabled, alternate_mode);
    return submit_configuration(connection, configuration, events, test_only, expect_success);
}

static int set_faults(int faults)
{
    return invoke_on_server_thread(output_management_set_faults, &faults);
}

static int same_head_state(const struct output_management_head_state *a,
                           const struct output_management_head_state *b)
{
    return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height
        && a->refresh == b->refresh && a->transform == b->transform
        && a->scale_milli == b->scale_milli && a->enabled == b->enabled && a->in_layout == b->in_layout;
}

static int test_partial_apply(struct client_connection *connection,
                              struct zwlr_output_manager_v1 *manager, struct output_events *events)
{
    int added = events->output_count;
    const int initial_done = events->manager_done_count;
    struct output_management_server_state before;
    struct output_management_server_state after;
    if (!TEST_CHECK(invoke_on_server_thread(output_management_add_outputs, &added)
                    && added == events->output_count))
        return 0;
    while (!events->second_head || events->head_name_count < added || events->manager_done_count == initial_done) {
        if (!TEST_CHECK(wl_display_dispatch(connection->display) >= 0))
            return 0;
    }
    if (!TEST_CHECK(events->second_head && read_server_state(&before) && before.output_count == added)
        || !TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 1, 1))
        || !TEST_CHECK(read_server_state(&after) && after.first_head_commits == 0)
        || !TEST_CHECK(set_faults(REJECT_SECOND_APPLY))
        || !TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 0))
        || !TEST_CHECK(read_server_state(&after))
        || !TEST_CHECK(after.rejected_commits == 1 && after.first_head_commits == 1
                       && after.extra_heads_changed_at_rejection == added - 2))
        return 0;
    if (after.x != before.x || after.scale_milli != before.scale_milli
        || after.width != before.width || after.transform != before.transform
        || after.second_x != before.second_x || after.second_scale_milli != before.second_scale_milli) {
        TEST_ERROR("failed multi-output apply left the first head at x=%d, width=%d, scale=%d; expected %d, %d, %d",
                   after.x, after.width, after.scale_milli, before.x, before.width, before.scale_milli);
        return 0;
    }
    for (int i = 0; i < added - 2; ++i) {
        if (!TEST_CHECK(same_head_state(&before.extra_heads[i], &after.extra_heads[i])))
            return 0;
    }
    if (!TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 1))
        || !TEST_CHECK(read_server_state(&after))
        || !TEST_CHECK(after.x == -320 && after.width == 1600 && after.scale_milli == 1250
                       && after.transform == WL_OUTPUT_TRANSFORM_90)
        || !TEST_CHECK(after.second_x == 960 && after.second_scale_milli == 1500))
        return 0;
    for (int i = 0; i < added - 2; ++i) {
        const struct output_management_head_state *head = &after.extra_heads[i];
        if (!TEST_CHECK(head->x == 1820 + 1040 * i && head->y == 40 && head->width == 1024 + 64 * i
                        && head->height == 640 && head->refresh == 75000 + 25000 * i
                        && head->transform == WL_OUTPUT_TRANSFORM_180 && head->scale_milli == 1250
                        && head->enabled && head->in_layout))
            return 0;
    }
    TEST_LOG("[PASS] %d-output partial apply rollback and retry", added);
    return 1;
}

static int test_failed_restore(struct client_connection *connection,
                               struct zwlr_output_manager_v1 *manager, struct output_events *events)
{
    struct output_management_server_state before;
    struct output_management_server_state after;
    return TEST_CHECK(read_server_state(&before))
        && TEST_CHECK(set_faults(REJECT_SECOND_APPLY | REJECT_FIRST_RESTORE))
        && TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 1, 0, 0))
        && TEST_CHECK(read_server_state(&after) && after.rejected_commits == before.rejected_commits + 2)
        && TEST_CHECK(!after.pending_state && after.x == before.x && after.width == 1520
                      && after.scale_milli == 1750 && after.transform == WL_OUTPUT_TRANSFORM_180)
        && TEST_CHECK(after.second_x == before.second_x && after.second_width == before.second_width)
        && TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 1))
        && TEST_CHECK(read_server_state(&after) && after.width == before.width
                      && after.transform == before.transform && after.scale_milli == before.scale_milli);
}

static int test_restore_disabled_head(struct client_connection *connection,
                                      struct zwlr_output_manager_v1 *manager, struct output_events *events)
{
    struct output_management_server_state before;
    struct output_management_server_state after;
    if (!TEST_CHECK(request_multi_configuration(connection, manager, events, FIRST_ONLY, 0, 0, 1))
        || !TEST_CHECK(read_server_state(&before) && !before.second_enabled && !before.second_in_layout)
        || !TEST_CHECK(set_faults(REJECT_FIRST_DISABLE))
        || !TEST_CHECK(request_multi_configuration(connection, manager, events, SECOND_ONLY, 1, 0, 0))
        || !TEST_CHECK(read_server_state(&after) && after.rejected_commits == before.rejected_commits + 1)
        || !TEST_CHECK(after.second_enabled_at_rejection && !after.second_in_layout_at_rejection
                       && after.second_width_at_rejection == 1100)
        || !TEST_CHECK(after.enabled && after.width == before.width && after.x == before.x))
        return 0;
    if (after.second_enabled || after.second_in_layout
        || after.second_width != before.second_width || after.second_refresh != before.second_refresh
        || after.second_transform != before.second_transform || after.second_scale_milli != before.second_scale_milli) {
        TEST_ERROR("disabled head after rollback: enabled=%d, in layout=%d, width=%d/%d, refresh=%d/%d, transform=%d/%d, scale=%d/%d",
                   after.second_enabled, after.second_in_layout,
                   after.second_width, before.second_width, after.second_refresh, before.second_refresh,
                   after.second_transform, before.second_transform,
                   after.second_scale_milli, before.second_scale_milli);
        return 0;
    }
    for (int i = 0; i < events->output_count - 2; ++i) {
        if (!TEST_CHECK(!after.extra_heads[i].enabled && !after.extra_heads[i].in_layout
                        && same_head_state(&before.extra_heads[i], &after.extra_heads[i])))
            return 0;
    }
    return TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 1));
}

static int test_session_handoff(struct client_connection *connection,
                                 struct zwlr_output_manager_v1 *manager, struct output_events *events)
{
    struct output_management_server_state state;
    const int failed = events->configuration_failed_count;
    const int succeeded = events->configuration_succeeded_count;
    int switched = 0;
    struct zwlr_output_configuration_v1 *pending =
        create_multi_configuration(manager, events, ALL_HEADS, 1);
    if (!TEST_CHECK(pending))
        return 0;

    int ok = TEST_CHECK(invoke_on_server_thread(output_management_pause_frames, NULL));
    if (ok) {
        zwlr_output_configuration_v1_apply(pending);
        ok = TEST_CHECK(wl_display_roundtrip(connection->display) >= 0)
            && TEST_CHECK(read_server_state(&state) && state.pending_scale_milli == 1750)
            && TEST_CHECK(invoke_on_server_thread(output_management_switch_session, &switched) && switched);
    }
    while (ok && events->configuration_failed_count == failed
           && events->configuration_succeeded_count == succeeded && !events->configuration_cancelled_count)
        ok = TEST_CHECK(wl_display_dispatch(connection->display) >= 0);
    const int restored = invoke_on_server_thread(output_management_restore_session, NULL);
    const int resumed = invoke_on_server_thread(output_management_resume_frames, NULL);
    zwlr_output_configuration_v1_destroy(pending);
    return ok && TEST_CHECK(restored && resumed)
        && TEST_CHECK(wl_display_roundtrip(connection->display) >= 0)
        && TEST_CHECK(events->configuration_failed_count == failed + 1
                      && events->configuration_succeeded_count == succeeded)
        && TEST_CHECK(read_server_state(&state) && !state.pending_state
                      && state.width == 1600 && state.scale_milli == 1250
                      && state.transform == WL_OUTPUT_TRANSFORM_90)
        && TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 1));
}

static int test_unplug_during_apply(struct client_connection *connection,
                                   struct zwlr_output_manager_v1 *manager,
                                   struct output_events *events)
{
    struct output_management_server_state state;
    const int succeeded = events->configuration_succeeded_count;
    const int failed = events->configuration_failed_count;
    const uint32_t old_serial = events->serial;
    struct zwlr_output_configuration_v1 *pending =
        create_multi_configuration(manager, events, ALL_HEADS, 1);
    if (!TEST_CHECK(pending))
        return 0;

    int ok = TEST_CHECK(invoke_on_server_thread(output_management_pause_frames, NULL));
    if (ok) {
        zwlr_output_configuration_v1_apply(pending);
        ok = TEST_CHECK(wl_display_roundtrip(connection->display) >= 0)
            && TEST_CHECK(read_server_state(&state) && state.pending_state);
    }
    if (ok) {
        // An overlapping apply must be rejected without displacing the
        // original transaction or committing either head.
        ok = TEST_CHECK(request_multi_configuration(connection, manager, events, ALL_HEADS, 0, 0, 0))
            && TEST_CHECK(read_server_state(&state) && state.pending_state);
    }
    const int unplugged = invoke_on_server_thread(output_management_unplug_second, NULL);
    ok = ok && TEST_CHECK(unplugged);
    while (ok && events->configuration_failed_count < failed + 2
           && events->configuration_succeeded_count == succeeded && !events->configuration_cancelled_count)
        ok = TEST_CHECK(wl_display_dispatch(connection->display) >= 0);
    // The failed configuration must have been answered while frames were paused.
    ok = ok && TEST_CHECK(events->configuration_failed_count == failed + 2);
    const int resumed = invoke_on_server_thread(output_management_resume_frames, NULL);
    zwlr_output_configuration_v1_destroy(pending);
    if (!ok || !TEST_CHECK(resumed && wl_display_roundtrip(connection->display) >= 0)
        || !TEST_CHECK(events->configuration_failed_count == failed + 2)
        || !TEST_CHECK(events->configuration_succeeded_count == succeeded)
        || !TEST_CHECK(events->configuration_cancelled_count == 0)
        || !TEST_CHECK(events->second_head_finished_count == 1 && events->serial != old_serial)
        || !TEST_CHECK(read_server_state(&state) && state.output_count == events->output_count - 1
                       && !state.pending_state && state.enabled
                       && state.width == 1600 && state.x == -320 && state.scale_milli == 1250
                       && state.transform == WL_OUTPUT_TRANSFORM_90))
        return 0;

    const int requests = state.request_count;
    struct zwlr_output_configuration_v1 *stale =
        zwlr_output_manager_v1_create_configuration(manager, old_serial);
    if (!TEST_CHECK(stale))
        return 0;
    zwlr_output_configuration_v1_add_listener(stale, &configuration_listener, events);
    zwlr_output_configuration_v1_disable_head(stale, events->head);
    for (int i = 0; i < events->output_count - 2; ++i)
        zwlr_output_configuration_v1_disable_head(stale, events->extra_heads[i]);
    zwlr_output_configuration_v1_apply(stale);
    ok = TEST_CHECK(wl_display_roundtrip(connection->display) >= 0)
        && TEST_CHECK(events->configuration_cancelled_count == 1)
        && TEST_CHECK(events->configuration_failed_count == failed + 2
                      && events->configuration_succeeded_count == succeeded)
        && TEST_CHECK(read_server_state(&state) && state.request_count == requests && state.enabled);
    zwlr_output_configuration_v1_destroy(stale);
    return ok;
}

int protocol_test_run(const char *socket_name)
{
    struct client_connection connection;
    struct zwlr_output_manager_v1 *manager = NULL;
    const char *output_count = getenv("TREELAND_TEST_OUTPUT_COUNT");
    const long requested = output_count ? strtol(output_count, NULL, 10) : 2;
    if (!TEST_CHECK(requested >= 2 && requested <= 2 + OUTPUT_MANAGEMENT_MAX_EXTRA_HEADS))
        return 1;
    struct output_events events = { .output_count = (int)requested };
    struct output_management_server_state state = { 0 };
    int stage = 0;
    int result = 1;

    if (!client_connect(&connection, socket_name))
        return 1;

    manager = client_bind(&connection, "zwlr_output_manager_v1",
                                 &zwlr_output_manager_v1_interface, 4);
    if (!manager)
        goto done;
    stage = 1;
    zwlr_output_manager_v1_add_listener(manager, &manager_listener, &events);
    if (wl_display_roundtrip(connection.display) < 0 || !events.head || !events.manager_done_count
        || !events.head_name_count || !events.head_description_count || !events.head_enabled_count
        || !events.head_current_mode_count || !events.head_position_count || !events.head_transform_count
        || !events.head_scale_count || !events.head_adaptive_sync_count || !events.mode
        || !events.mode_size_count)
        goto done;

    stage = 2;
    struct zwlr_output_configuration_v1 *configuration =
        create_enabled_configuration(manager, &events, 0, 0, WL_OUTPUT_TRANSFORM_NORMAL,
                                     wl_fixed_from_int(1));
    if (!configuration)
        goto done;
    stage = 3;
    zwlr_output_configuration_v1_test(configuration);
    if (wl_display_roundtrip(connection.display) < 0 || events.configuration_succeeded_count != 1
        || events.configuration_failed_count || events.configuration_cancelled_count) {
        zwlr_output_configuration_v1_destroy(configuration);
        goto done;
    }
    zwlr_output_configuration_v1_destroy(configuration);
    if (wl_display_roundtrip(connection.display) < 0)
        goto done;

    stage = 4;
    configuration = zwlr_output_manager_v1_create_configuration(manager, events.serial);
    if (!configuration)
        goto done;
    zwlr_output_configuration_v1_add_listener(configuration, &configuration_listener, &events);
    zwlr_output_configuration_v1_disable_head(configuration, events.head);
    stage = 5;
    zwlr_output_configuration_v1_test(configuration);
    if (wl_display_roundtrip(connection.display) < 0 || events.configuration_succeeded_count != 2
        || events.configuration_failed_count || events.configuration_cancelled_count) {
        zwlr_output_configuration_v1_destroy(configuration);
        goto done;
    }
    zwlr_output_configuration_v1_destroy(configuration);
    if (wl_display_roundtrip(connection.display) < 0)
        goto done;

    stage = 6;
    configuration = create_enabled_configuration(manager, &events, 37, 53, WL_OUTPUT_TRANSFORM_90,
                                                 wl_fixed_from_int(2));
    if (!configuration)
        goto done;
    stage = 7;
    if (!TEST_CHECK(submit_configuration(&connection, configuration, &events, 0, 1)))
        goto done;
    stage = 8;
    if (!read_server_state(&state) || state.output_count != 1 || state.transform != WL_OUTPUT_TRANSFORM_90
        || !state.enabled || state.x != 37 || state.y != 53 || state.scale_milli != 2000)
        goto done;
    // Dispatch the events the commit produced (a new serial for the next
    // configuration) before creating it.
    if (wl_display_roundtrip(connection.display) < 0)
        goto done;

    stage = 9;
    configuration = create_enabled_configuration(manager, &events, 0, 0, WL_OUTPUT_TRANSFORM_NORMAL,
                                                 wl_fixed_from_int(1));
    if (!configuration)
        goto done;
    stage = 10;
    if (!TEST_CHECK(submit_configuration(&connection, configuration, &events, 0, 1)))
        goto done;
    stage = 11;
    if (!read_server_state(&state) || state.transform != WL_OUTPUT_TRANSFORM_NORMAL || state.x || state.y
        || state.scale_milli != 1000)
        goto done;

    stage = 12;
    if (!test_partial_apply(&connection, manager, &events))
        goto done;

    stage = 13;
    if (!test_failed_restore(&connection, manager, &events))
        goto done;

    stage = 14;
    if (!test_restore_disabled_head(&connection, manager, &events))
        goto done;

    stage = 15;
    if (!test_session_handoff(&connection, manager, &events))
        goto done;

    stage = 16;
    if (!test_unplug_during_apply(&connection, manager, &events))
        goto done;

    stage = 17;
    zwlr_output_manager_v1_stop(manager);
    if (wl_display_roundtrip(connection.display) < 0 || events.manager_finished_count != 1)
        goto done;

    if (events.mode)
        zwlr_output_mode_v1_release(events.mode);
    if (events.second_head)
        zwlr_output_head_v1_release(events.second_head);
    for (int i = 0; i < events.output_count - 2; ++i)
        zwlr_output_head_v1_release(events.extra_heads[i]);
    zwlr_output_head_v1_release(events.head);
    result = 0;

done:
    if (result) {
        read_server_state(&state);
        TEST_ERROR(
                "wlr-output-management failure at stage %d: serial=%u events=(head=%p mode=%p done=%d finished=%d name=%d description=%d enabled=%d current-mode=%d position=%d transform=%d scale=%d adaptive-sync=%d mode-size=%d mode-refresh=%d succeeded=%d failed=%d cancelled=%d) server=(outputs=%d enabled=%d position=%d,%d transform=%d scale-milli=%d pending=%d/%d/%d request=%d/%d/%d/%d)\n",
                stage, events.serial, (void *)events.head, (void *)events.mode,
                events.manager_done_count, events.manager_finished_count, events.head_name_count,
                events.head_description_count, events.head_enabled_count,
                events.head_current_mode_count, events.head_position_count,
                events.head_transform_count, events.head_scale_count,
                events.head_adaptive_sync_count, events.mode_size_count,
                events.mode_refresh_count, events.configuration_succeeded_count,
                events.configuration_failed_count, events.configuration_cancelled_count,
                state.output_count, state.enabled, state.x, state.y,
                state.transform, state.scale_milli, state.pending_state,
                state.pending_transform, state.pending_scale_milli,
                state.request_count, state.last_request_test,
                state.last_request_transform, state.last_request_scale_milli);
    }
    if (manager)
        wl_proxy_destroy((struct wl_proxy *)manager);
    client_disconnect(&connection);
    return result;
}
