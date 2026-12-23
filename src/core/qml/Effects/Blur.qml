// Copyright (C) 2024-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

import QtQuick
import QtQuick.Effects
import QtQuick.Shapes
import Waylib.Server
import Treeland

Item {
    id: root

    property real radius: 0
    property rect frameRect: Qt.rect(0, 0, width, height)
    property bool radiusEnabled: radius > 0
    property QtObject effectConfig: WaylandServer.config
    readonly property bool backgroundAllowed: effectConfig?.effectBackground ?? true
    property int blurMax: effectConfig?.blurStrength ?? 0
    property bool blurEnabled: backgroundAllowed && (effectConfig?.blurStrength ?? 0) > 0
        && blurMax > 0 && blurAmount > 0
    property real blurAmount: effectConfig?.blurAmount ?? 0
    property real multiplier: effectConfig?.blurMultiplier ?? 0
    property real brightness: 0.0
    property real contrast: 0.0
    property real saturation: effectConfig?.glassSaturation ?? 0
    property real glassSpecular: effectConfig?.glassSpecular ?? 0
    property real glassTint: 0.0
    property bool glassEnabled: effectConfig?.glassEnabled ?? false
    property Item effectContent: blitterLoader.item?.effectContent ?? null
    property bool contentOffscreen: false
    property bool effectEnabled: true
    // Geometric slope cap fed to the glass shader (refractionMaxTan) and to
    // damageExpansion below. Single source so the two can never desync.
    property real refractionMaxTan: 3.3
    // ext-background-effect-v1 blur region, in surface-local coordinates
    // (which are also this item's local coordinates). An empty list, or a
    // region that covers the whole surface, means no per-region mask is
    // applied and the pre-region full-surface behaviour is preserved.
    property var blurRegionRects: []
    property bool blurRegionCoversSurface: false

    // Worst-case backdrop sampling margin, matching the blur pyramid and
    // Liquid Glass refraction reach. The same value is fed to the blitter's
    // damage node so backdrop changes near an edge invalidate the right area.
    readonly property int damageExpansion:
        (blurMax > 0
         ? Math.ceil(blurMax * (1 + Math.max(multiplier, 0)))
         : 0)
        + (glassEnabled
           ? Math.max(2, Math.ceil(
                 Math.min(Math.min((effectConfig?.glassBezel ?? 30) * 0.85,
                                   (effectConfig?.glassThickness ?? 30) * 0.75),
                          48)
                 * Math.max(refractionMaxTan / 2.75, 1)))
           : 0)

    // Normalize the protocol region once. Invalid, non-finite or degenerate
    // rectangles are ignored so malformed input cannot break the mask or force
    // a needless full-surface effect.
    readonly property var validRegionRects: {
        const result = []
        const rects = blurRegionRects
        if (!rects || !rects.length)
            return result
        for (let i = 0; i < rects.length; ++i) {
            const r = rects[i]
            if (!r)
                continue
            const rx = Number(r.x), ry = Number(r.y)
            const rw = Number(r.width), rh = Number(r.height)
            if (!isFinite(rx) || !isFinite(ry) || !isFinite(rw) || !isFinite(rh)
                || rw <= 0 || rh <= 0)
                continue
            result.push({ x: rx, y: ry, width: rw, height: rh })
        }
        return result
    }
    readonly property bool useRegionMask:
        validRegionRects.length > 0 && !blurRegionCoversSurface
    // A single axis-aligned region needs only an item clip. The texture mask
    // and its extra MultiEffect layer are reserved for disjoint regions.
    readonly property bool useSingleRegionClip: useRegionMask && validRegionRects.length === 1
    readonly property bool useMultiRegionMask: useRegionMask && validRegionRects.length > 1
    readonly property rect singleRegion: {
        if (!useSingleRegionClip)
            return Qt.rect(0, 0, 0, 0)
        const r = validRegionRects[0]
        return Qt.rect(r.x, r.y, r.width, r.height)
    }

    // Region bounds are in this item's local coordinates. For a partial
    // blur region we keep the public item full-sized (so all callers keep
    // surface-local coordinates) and crop only the internal effect/blitter.
    readonly property rect regionBounds: {
        if (!useRegionMask)
            return Qt.rect(0, 0, width, height)
        var x1 = Infinity, y1 = Infinity, x2 = -Infinity, y2 = -Infinity
        for (let i = 0; i < validRegionRects.length; ++i) {
            const r = validRegionRects[i]
            const left = Math.max(0, r.x), top = Math.max(0, r.y)
            const right = Math.min(width, r.x + r.width)
            const bottom = Math.min(height, r.y + r.height)
            if (left >= right || top >= bottom)
                continue
            x1 = Math.min(x1, left)
            y1 = Math.min(y1, top)
            x2 = Math.max(x2, right)
            y2 = Math.max(y2, bottom)
        }
        if (x2 <= x1 || y2 <= y1)
            return Qt.rect(0, 0, 0, 0)
        return Qt.rect(x1, y1, x2 - x1, y2 - y1)
    }

    readonly property rect renderBounds: {
        if (!useRegionMask)
            return Qt.rect(0, 0, width, height)
        if (regionBounds.width <= 0 || regionBounds.height <= 0)
            return Qt.rect(0, 0, 0, 0)
        const pad = Math.max(0, damageExpansion)
        const x = Math.max(0, Math.floor(regionBounds.x - pad))
        const y = Math.max(0, Math.floor(regionBounds.y - pad))
        const right = Math.min(width, Math.ceil(regionBounds.x + regionBounds.width + pad))
        const bottom = Math.min(height, Math.ceil(regionBounds.y + regionBounds.height + pad))
        if (right <= x || bottom <= y)
            return Qt.rect(0, 0, 0, 0)
        return Qt.rect(x, y, right - x, bottom - y)
    }
    readonly property real renderX: renderBounds.x
    readonly property real renderY: renderBounds.y
    readonly property real renderWidth: renderBounds.width
    readonly property real renderHeight: renderBounds.height
    readonly property bool hasRenderArea: renderWidth > 0 && renderHeight > 0
    readonly property rect localFrameRect: Qt.rect(frameRect.x - renderX,
                                                   frameRect.y - renderY,
                                                   frameRect.width,
                                                   frameRect.height)
    // A cropped region in either straight strip of the rounded frame never
    // reaches a rounded edge. The blur can then draw directly in its clip.
    readonly property bool clipTraditionalBlur: {
        if (!radiusEnabled)
            return false
        const area = regionBounds
        const r = Math.max(0, Math.min(radius, frameRect.width / 2, frameRect.height / 2))
        const left = area.x - frameRect.x
        const top = area.y - frameRect.y
        const right = frameRect.x + frameRect.width - area.x - area.width
        const bottom = frameRect.y + frameRect.height - area.y - area.height
        const guard = 2
        return Math.min(left, right, top, bottom) < guard
            || (Math.min(left, right) < r + guard && Math.min(top, bottom) < r + guard)
    }
    // Vulkan traditional blur is rendered by Waylib's built-in QRhi pyramid
    // instead of a QML MultiEffect layer chain. The config is forwarded to
    // RenderBufferBlitter; GLES2 and Liquid Glass keep the existing QML path.
    readonly property bool useVulkanFastBlur:
        GraphicsInfo.api === GraphicsInfo.Vulkan && !glassEnabled
        && validRegionRects.length <= 64
    readonly property var vulkanBlurConfig: ({
        "active": useVulkanFastBlur,
        "blurEnabled": blurEnabled,
        "blurAmount": blurAmount,
        "blurMax": blurMax,
        "blurMultiplier": multiplier,
        "saturation": 0.2,
        "radius": radiusEnabled ? radius : 0,
        "frameRect": Qt.rect(localFrameRect.x, localFrameRect.y,
                             localFrameRect.width, localFrameRect.height),
        "regionRects": useRegionMask
                        ? validRegionRects.map(function(r) {
                              return {
                                  "x": r.x - renderX,
                                  "y": r.y - renderY,
                                  "width": r.width,
                                  "height": r.height
                              }
                          })
                        : []
    })

    // Explicit content revision for the blitter's independent scene graph.
    // Every parameter that can alter the rendered effect content bumps this
    // counter, which reaches WRenderBufferBlitter -> WRenderBufferNode ->
    // WSGDamageBackdropNode::DirtyContent.
    property int contentRevision: 0
    readonly property string contentSignature: {
        var signature = [
            blurEnabled, blurMax, blurAmount, multiplier, glassEnabled, glassSpecular, glassTint,
            brightness, contrast, saturation, radius, radiusEnabled,
            frameRect.x, frameRect.y, frameRect.width, frameRect.height,
            renderX, renderY, renderWidth, renderHeight,
            useRegionMask, blurRegionCoversSurface,
            effectConfig?.glassBezel ?? 30,
            effectConfig?.glassThickness ?? 30,
            effectConfig?.glassProfilePower ?? 2.0,
            refractionMaxTan, effectEnabled, contentOffscreen
        ].join("|")
        for (let i = 0; i < validRegionRects.length; ++i) {
            const r = validRegionRects[i]
            signature += "|" + r.x + "," + r.y + "," + r.width + "," + r.height
        }
        return signature
    }
    onContentSignatureChanged: contentRevision += 1

    readonly property Item content: blitterLoader.item?.content ?? null
    property alias offscreen: root.contentOffscreen
    // Child items render as an overlay above the blur/glass layer and persist when the blitter unloads.
    default property alias data: contentContainer.data

    z: parent ? (parent.z ? parent.z - 1 : -1) : -1
    anchors.fill: parent

    // Unload RenderBufferBlitter entirely when background effects are disabled
    // so it neither allocates a backing texture nor blits the framebuffer.
    Loader {
        id: blitterLoader
        x: root.renderX
        y: root.renderY
        width: root.renderWidth
        height: root.renderHeight
        active: root.backgroundAllowed && root.effectEnabled && root.hasRenderArea
        sourceComponent: RenderBufferBlitter {
            id: blitter
            anchors.fill: parent
            // Keep RenderBufferBlitter.offscreen at its default true (do not bind
            // root.contentOffscreen); setting it false paints the raw unblurred
            // texture over the effect output.
            smooth: true
            damageExpansion: root.damageExpansion
            contentRevision: root.contentRevision
            vulkanBlurConfig: root.vulkanBlurConfig

            readonly property Item effectContent: contentLoader

            // ext-background-effect-v1 region mask. It lives inside the blitter
            // content on purpose: the blitter itself must stay in the main
            // WBufferRenderer so it can still copy the real backdrop. A QML
            // layer wrapped around the blitter would move that copy into the
            // layer FBO, so the effect would sample an empty layer instead of
            // the desktop (and the Vulkan path fails closed).
            // Apply the region mask to the finished effect output. This item is
            // still inside the blitter content tree, so masking it never
            // changes what the blitter copies as the backdrop. A single
            // rectangular region is clipped directly, avoiding the mask
            // ShaderEffectSource and an extra MultiEffect render pass.
            Item {
                id: effectClip
                x: root.useSingleRegionClip ? root.singleRegion.x - root.renderX : 0
                y: root.useSingleRegionClip ? root.singleRegion.y - root.renderY : 0
                width: root.useSingleRegionClip ? root.singleRegion.width : blitter.width
                height: root.useSingleRegionClip ? root.singleRegion.height : blitter.height
                clip: root.useSingleRegionClip && !root.useVulkanFastBlur

                Item {
                    id: effectHost
                    x: root.useSingleRegionClip ? -effectClip.x : 0
                    y: root.useSingleRegionClip ? -effectClip.y : 0
                    width: blitter.width
                    height: blitter.height
                    layer.enabled: root.useMultiRegionMask && !root.useVulkanFastBlur
                    layer.effect: MultiEffect {
                        autoPaddingEnabled: false
                        maskEnabled: root.useMultiRegionMask && !root.useVulkanFastBlur
                        maskSource: maskLoader.item
                    }

                    Loader {
                        id: maskLoader
                        anchors.fill: parent
                        // The mask texture is only needed for multiple disjoint rects.
                        active: root.useMultiRegionMask && !root.useVulkanFastBlur
                        sourceComponent: ShaderEffectSource {
                            id: regionMaskSource
                            // opacity 0 keeps the mask texture off screen without
                            // affecting the grabbed texture: the layer grab renders the
                            // source item, not this item's opacity node.
                            width: effectHost.width
                            height: effectHost.height
                            opacity: 0
                            hideSource: true
                            live: false
                            sourceItem: Item {
                                width: effectHost.width
                                height: effectHost.height
                                Repeater {
                                    model: root.validRegionRects
                                    Rectangle {
                                        x: modelData.x - root.renderX
                                        y: modelData.y - root.renderY
                                        width: modelData.width
                                        height: modelData.height
                                        color: "white"
                                    }
                                }
                            }
                            Component.onCompleted: scheduleUpdate()
                            Connections {
                                target: root
                                function onRenderBoundsChanged() {
                                    regionMaskSource.scheduleUpdate()
                                }
                                function onValidRegionRectsChanged() {
                                    regionMaskSource.scheduleUpdate()
                                }
                            }
                        }
                    }

                    // Dispatch between Liquid Glass and traditional blur via a Loader so only
                    // the active branch is instantiated.  Toggling the DConfig key unloads one
                    // Component and loads the other.
                    Loader {
                        id: contentLoader
                        anchors.fill: parent
                        sourceComponent: root.glassEnabled
                                         ? glassComponent
                                         : (root.useVulkanFastBlur ? emptyBlurComponent
                                                                   : blurComponent)
                        visible: !root.contentOffscreen
                    }
                }
            }

            Component {
                id: emptyBlurComponent
                Item {
                    objectName: "vulkanBlurPlaceholder"
                }
            }

            Component {
                id: glassComponent
                GlassEffect {
                    anchors.fill: parent
                    source: blitter.content
                    radius: root.radiusEnabled ? root.radius : 0
                    frameRect: root.localFrameRect
                    blurEnabled: root.blurEnabled
                    blurMax: root.blurMax
                    blurAmount: root.blurAmount
                    blurMultiplier: root.multiplier
                    bezelWidth: root.effectConfig?.glassBezel ?? 30
                    thickness: root.effectConfig?.glassThickness ?? 30
                    ior: 1.33
                    specular: root.glassSpecular
                    tint: root.glassTint
                    brightness: root.brightness
                    contrast: root.contrast
                    saturation: root.saturation
                    contentEdgePull: 0.0
                    contentRampEnd: 0.0
                    refractionMaxTan: root.refractionMaxTan
                    profilePower: root.effectConfig?.glassProfilePower ?? 2.0
                    innerShadow: 0.0
                }
            }

            Component {
                id: blurComponent
                Item {
                    anchors.fill: parent

                    MultiEffect {
                        id: blur
                        anchors.fill: parent
                        layer.enabled: root.clipTraditionalBlur
                        smooth: root.clipTraditionalBlur
                        opacity: root.clipTraditionalBlur ? 0 : 1
                        source: blitter.content
                        autoPaddingEnabled: false
                        blurEnabled: root.blurEnabled
                        blur: root.blurAmount
                        blurMax: root.blurMax
                        blurMultiplier: root.multiplier
                        saturation: 0.2
                    }

                    Loader {
                        anchors.fill: parent
                        active: root.clipTraditionalBlur
                        sourceComponent: FrameClip {
                            source: blur
                            geometry: ({ rect: root.localFrameRect, radius: root.radius })
                        }
                    }
                }
            }
        }
    }

    Item {
        id: contentContainer
        anchors.fill: parent
    }
}
