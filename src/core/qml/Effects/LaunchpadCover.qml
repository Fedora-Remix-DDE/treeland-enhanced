// Copyright (C) 2024-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

import QtQuick
import QtQuick.Effects
import Treeland
import Waylib.Server

Item {
    id: root
    readonly property QtObject effectConfig: root.wrapper.desktop?.config ?? WaylandServer.config
    readonly property bool enableAnimation: effectConfig?.animationLaunchpadCover ?? true
    clip: true

    required property SurfaceWrapper wrapper
    required property WaylandOutput output

    property bool mapped: false

    readonly property bool backgroundAllowed: effectConfig?.effectBackground ?? true
    readonly property int blurMax: effectConfig?.blurStrength ?? 0
    readonly property real blurAmount: effectConfig?.blurAmount ?? 0
    readonly property real multiplier: effectConfig?.blurMultiplier ?? 0
    readonly property bool blurEnabled: backgroundAllowed && blurMax > 0 && blurAmount > 0
    readonly property bool glassEnabled: effectConfig?.glassEnabled ?? false
    readonly property real glassSaturation: effectConfig?.glassSaturation ?? 0
    readonly property real glassSpecular: effectConfig?.glassSpecular ?? 0

    // Everything that changes the cached wallpaper-blur pixels is listed here.
    // Launcher page motion only moves the item that displays the cached
    // texture, so it never produces a cache refresh.
    readonly property string cacheSignature: [
        width, height,
        Window.window ? Window.window.devicePixelRatio : 1.0,
        backgroundAllowed, blurEnabled, blurMax, blurAmount, multiplier,
        glassEnabled, glassSaturation, glassSpecular,
        effectConfig?.glassBezel ?? 30,
        effectConfig?.glassThickness ?? 30,
        effectConfig?.glassProfilePower ?? 2.0
    ].join("|")

    function refreshCache() {
        if (!blurredWallpaper)
            return
        blurredWallpaper.scheduleUpdate()
    }

    z: (wrapper.z ?? 0) - 1
    anchors.fill: wrapper

    // The launchpad cover only blurs its own wallpaper, never the windows
    // behind the cover. Cache that composition in a texture so dragging the
    // launcher neither re-samples the composited desktop nor runs the blur
    // shaders every frame. This fullscreen opaque backing keeps the cover
    // recognizable as an occluder by the damage graph, which lets hidden
    // workspace windows (and their backdrop blur effects) be culled.
    Rectangle {
        objectName: "launchpadCoverBackdrop"
        anchors.fill: parent
        color: "black"
    }

    ShaderEffectSource {
        id: blurredWallpaper
        objectName: "launchpadBlurredWallpaper"
        anchors.fill: parent
        hideSource: true
        // Refresh only on explicit invalidation: wallpaper surface changes
        // and commits, output/DPR/size changes, effect parameters and the
        // initial mapping. Rendering the launcher pages does not touch it.
        live: false
        recursive: false
        smooth: true
        scale: root.mapped ? 1.4 : 1
        Behavior on scale {
            enabled: root.enableAnimation
            PropertyAnimation {
                duration: 1000
                easing.type: Easing.OutExpo
            }
        }

        sourceItem: Item {
            id: blurSource
            objectName: "launchpadBlurSource"
            width: root.width
            height: root.height

            Wallpaper {
                id: wallpaper
                objectName: "launchpadWallpaper"
                anchors.fill: parent
                output: root.output
                workspace: root.wrapper.desktop.workspace.current
                smooth: true

                onSurfaceChanged: root.refreshCache()

                Connections {
                    target: wallpaper.surface
                    function onCommit() {
                        root.refreshCache()
                    }
                }
            }

            Loader {
                anchors.fill: parent
                active: root.backgroundAllowed
                sourceComponent: root.glassEnabled ? glassComponent : blurComponent
            }
        }
    }

    // Keep the darkening layer fullscreen and outside the cached texture so
    // it never needs to be re-rendered when the cached wallpaper scales.
    Rectangle {
        objectName: "launchpadCoverTint"
        anchors.fill: parent
        color: "black"
        opacity: 0.6
    }

    Component {
        id: glassComponent
        GlassEffect {
            anchors.fill: parent
            source: wallpaper
            radius: 0
            blurEnabled: root.blurEnabled
            blurMax: root.blurMax
            blurAmount: root.blurAmount
            blurMultiplier: root.multiplier
            bezelWidth: root.effectConfig?.glassBezel ?? 30
            thickness: root.effectConfig?.glassThickness ?? 30
            ior: 1.33
            specular: root.glassSpecular
            tint: 0.0
            brightness: 0.0
            contrast: 0.0
            saturation: root.glassSaturation
            contentEdgePull: 0.0
            contentRampEnd: 0.0
            refractionMaxTan: 3.3
            profilePower: root.effectConfig?.glassProfilePower ?? 2.0
            innerShadow: 0.0
        }
    }

    Component {
        id: blurComponent
        MultiEffect {
            anchors.fill: parent
            source: wallpaper
            autoPaddingEnabled: false
            blurEnabled: root.blurEnabled
            blur: root.blurAmount
            blurMax: root.blurMax
            blurMultiplier: root.multiplier
            saturation: 0.2
        }
    }

    opacity: root.mapped ? 1 : 0
    Behavior on opacity {
        enabled: root.enableAnimation
        PropertyAnimation {
            duration: 400
            easing.type: Easing.OutExpo
        }
    }

    onCacheSignatureChanged: refreshCache()
    onMappedChanged: {
        if (root.mapped)
            refreshCache()
        WaylandServer.setLaunchpadMapped(root.output, root.mapped)
    }
    onVisibleChanged: {
        if (root.visible)
            refreshCache()
    }
    Component.onCompleted: refreshCache()
}
