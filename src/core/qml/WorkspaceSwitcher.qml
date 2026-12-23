// Copyright (C) 2024-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

import QtQuick
import Treeland

Item {
    id: root
    required property Workspace workspaceManager
    anchors.fill: parent
    visible: root.workspaceManager.animationController.running
    Rectangle {
        anchors.fill: parent
        color: "black"
    }

    Repeater {
        model: WaylandServer.rootContainer.outputModel
        Item {
            id: animationDelegate

            required property int index
            required property QtObject output
            readonly property real localAnimationScaleFactor: width / root.workspaceManager.animationController.refWidth
            clip: true
            x: output.outputItem.x
            y: output.outputItem.y
            width: output.outputItem.width
            height: output.outputItem.height
            visible: output.source

            Row {
                id: movingPages
                x: - root.workspaceManager.animationController.viewportPos * animationDelegate.localAnimationScaleFactor
                spacing: root.workspaceManager.animationController.refGap * animationDelegate.localAnimationScaleFactor
                Repeater {
                    model: root.workspaceManager.models
                    delegate: Item {
                        width: animationDelegate.output.outputItem.width
                        height: animationDelegate.output.outputItem.height
                        id: workspaceDelegate
                        required property WorkspaceModel workspace
                        Loader {
                            anchors.fill: parent
                            // Keep adjacent pages warm without rendering
                            // distant workspaces during the transition.
                            active: movingPages.x + workspaceDelegate.x > -2 * width
                                && movingPages.x + workspaceDelegate.x < animationDelegate.width + width
                            sourceComponent: Item {
                                Wallpaper {
                                    anchors.fill: parent
                                    workspace: workspaceDelegate.workspace
                                    output: animationDelegate.output.outputItem.output
                                }

                                WorkspaceProxy {
                                    workspace: workspaceDelegate.workspace
                                    output: animationDelegate.output
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
