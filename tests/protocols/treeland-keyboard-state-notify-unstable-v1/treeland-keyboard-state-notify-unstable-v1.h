// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct keyboard_state_notify_test_state {
    int watcher_valid;
    int seat_valid;
    int wseat_valid;
};

void keyboard_state_notify_query_latest(void *data);

#ifdef __cplusplus
}
#endif
