// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

enum output_management_fault {
    REJECT_SECOND_APPLY = 1,
    REJECT_FIRST_RESTORE = 2,
    REJECT_FIRST_DISABLE = 4,
};

enum { OUTPUT_MANAGEMENT_MAX_EXTRA_HEADS = 2 };

struct output_management_head_state {
    int x;
    int y;
    int width;
    int height;
    int refresh;
    int transform;
    int scale_milli;
    int enabled;
    int in_layout;
};

struct output_management_server_state {
    int output_count;
    int x;
    int y;
    int enabled;
    int transform;
    int scale_milli;
    int width;
    int second_x;
    int second_enabled;
    int second_in_layout;
    int second_width;
    int second_refresh;
    int second_transform;
    int second_scale_milli;
    int second_enabled_at_rejection;
    int second_in_layout_at_rejection;
    int second_width_at_rejection;
    int rejected_commits;
    int first_head_commits;
    int extra_heads_changed_at_rejection;
    struct output_management_head_state extra_heads[OUTPUT_MANAGEMENT_MAX_EXTRA_HEADS];
    int pending_state;
    int pending_transform;
    int pending_scale_milli;
    int request_count;
    int last_request_test;
    int last_request_transform;
    int last_request_scale_milli;
};
