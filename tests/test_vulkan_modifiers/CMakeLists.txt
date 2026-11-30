# SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
find_package(Qt6 6.8 REQUIRED COMPONENTS Test Gui)

add_executable(test_vulkan_modifiers main.cpp)
target_link_libraries(test_vulkan_modifiers PRIVATE
    Waylib::WaylibServer
    Qt6::Test
    Qt6::Gui
)
add_test(NAME test_vulkan_modifiers COMMAND test_vulkan_modifiers)
set_tests_properties(test_vulkan_modifiers PROPERTIES
    ENVIRONMENT "WLR_BACKENDS=headless;WLR_RENDERER=vulkan;QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60
)
