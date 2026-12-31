# Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
# SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

find_package(Qt6 REQUIRED COMPONENTS Test)

add_executable(test_backlight_matching main.cpp)

target_link_libraries(test_backlight_matching
    PRIVATE
        libtreeland
        Qt::Test
)

add_test(NAME test_backlight_matching COMMAND test_backlight_matching)

set_property(TEST test_backlight_matching PROPERTY
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

set_property(TEST test_backlight_matching PROPERTY
    TIMEOUT 10
)
