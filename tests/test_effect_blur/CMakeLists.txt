find_package(Qt6 REQUIRED COMPONENTS Test Core Gui Qml Quick QuickControls2 ShaderTools)

qt_standard_project_setup(REQUIRES 6.4)

if(QT_KNOWN_POLICY_QTP0001)
    qt_policy(SET QTP0001 NEW)
endif()
if(POLICY CMP0071)
    cmake_policy(SET CMP0071 NEW)
endif()

find_package(PkgConfig REQUIRED)
pkg_search_module(PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
pkg_search_module(WAYLAND REQUIRED IMPORTED_TARGET wayland-server)

set(GLASS_SHADER_DIR "${CMAKE_SOURCE_DIR}/misc/shaders")
set(BLUR_EFFECT_QML "${CMAKE_SOURCE_DIR}/src/core/qml/Effects/Blur.qml")
set_source_files_properties(${BLUR_EFFECT_QML} PROPERTIES QT_RESOURCE_ALIAS "Blur.qml")
set(GLASS_EFFECT_QML "${CMAKE_SOURCE_DIR}/src/core/qml/Effects/GlassEffect.qml")
set_source_files_properties(${GLASS_EFFECT_QML} PROPERTIES QT_RESOURCE_ALIAS "GlassEffect.qml")
set(FRAME_CLIP_QML "${CMAKE_SOURCE_DIR}/src/core/qml/FrameClip.qml")
set_source_files_properties(${FRAME_CLIP_QML} PROPERTIES QT_RESOURCE_ALIAS "FrameClip.qml")
set(LAUNCHPAD_COVER_QML "${CMAKE_SOURCE_DIR}/src/core/qml/Effects/LaunchpadCover.qml")
set_source_files_properties(${LAUNCHPAD_COVER_QML} PROPERTIES QT_RESOURCE_ALIAS "LaunchpadCover.qml")

add_executable(test_effect_blur main.cpp)
target_include_directories(test_effect_blur PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/src/surface"
)
target_compile_definitions(test_effect_blur PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    TEST_BLUR_IMPORT_PATH="${PROJECT_BINARY_DIR}/tests/test_effect_blur"
    WLR_USE_UNSTABLE
)
qt_add_qml_module(test_effect_blur
    URI TestBlur
    VERSION "1.0"
    QML_FILES
        ${BLUR_EFFECT_QML}
        ${GLASS_EFFECT_QML}
        ${FRAME_CLIP_QML}
        ${LAUNCHPAD_COVER_QML}
        BlurScene.qml
        LaunchpadScene.qml
        BlurStressScene.qml
        BlurSubviewScene.qml
)
qt_add_shaders(test_effect_blur "test_blur_shaders"
    PRECOMPILE
    OPTIMIZED
    PREFIX
        "/shaders"
    BASE
        ${GLASS_SHADER_DIR}
    FILES
        ${GLASS_SHADER_DIR}/liquidglass.vert
        ${GLASS_SHADER_DIR}/liquidglass.frag
)
target_link_libraries(test_effect_blur PRIVATE
    Qt::Core
    Qt::Gui
    Qt::Qml
    Qt::Quick
    Qt::QuickControls2
    Qt::Test
    Waylib::WaylibServer
    PkgConfig::PIXMAN
    PkgConfig::WAYLAND
)
set_target_properties(test_effect_blur PROPERTIES
    QT_QML_IMPORT_PATH "${PROJECT_BINARY_DIR}/waylib/src/server;${PROJECT_BINARY_DIR}"
)
foreach(backend gles2 vulkan)
    add_test(NAME test_effect_blur_${backend} COMMAND test_effect_blur)
    if(backend STREQUAL "vulkan")
        set(validation "VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation;VK_LAYER_VALIDATE_SYNC=1;")
    else()
        set(validation "MESA_DEBUG=context;")
    endif()
    set_tests_properties(test_effect_blur_${backend} PROPERTIES
        ENVIRONMENT "WLR_BACKENDS=headless;WLR_RENDERER=${backend};QT_QML_IMPORT_PATH=${PROJECT_BINARY_DIR}/waylib/src/server;${PROJECT_BINARY_DIR};${validation}"
        TIMEOUT 60
        SKIP_RETURN_CODE 77
        FAIL_REGULAR_EXPRESSION "VUID-;SYNC-HAZARD"
    )
endforeach()
