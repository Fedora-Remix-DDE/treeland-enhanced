# Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
# SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

find_package(Qt6 REQUIRED COMPONENTS Test)

add_executable(test_output_sync_policy main.cpp)

target_link_libraries(test_output_sync_policy
    PRIVATE
        libtreeland
        Qt::Test
)

add_test(NAME test_output_sync_policy COMMAND test_output_sync_policy)

set_property(TEST test_output_sync_policy PROPERTY
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

set_property(TEST test_output_sync_policy PROPERTY
    TIMEOUT 10
)
