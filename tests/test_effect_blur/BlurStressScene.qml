import QtQuick
import TestBlur

Item {
    id: root
    width: 800
    height: 600

    property int columns: 8
    property int rows: 4
    property int effectCount: 32
    property int radius: 12
    property int tick: 0
    property bool moveBackdrop: false
    property bool foregroundBar: false
    property bool foregroundSpot: false
    property bool backgroundEffect: true
    property int blurStrength: 60
    property real blurAmount: 0.6
    property alias config: config

    QtObject {
        id: config
        property bool effectBackground: root.backgroundEffect
        property int blurStrength: root.blurStrength
        property real blurAmount: root.blurAmount
        property real blurMultiplier: 0.0
        property bool glassEnabled: false
        property real glassSaturation: 0.0
        property real glassSpecular: 0.0
        property real glassBezel: 30
        property real glassThickness: 30
        property real glassProfilePower: 2.0
    }

    readonly property real cellWidth: width / columns
    readonly property real cellHeight: height / rows

    Rectangle {
        anchors.fill: parent
        z: -3
        color: "#102030"
    }

    // High-contrast backdrop so every blur has real work to do.
    Row {
        z: -3
        x: root.moveBackdrop ? -(root.tick % 10) : 0
        y: 0
        spacing: 0
        Repeater {
            model: Math.ceil((root.width + 10) / 10)
            Rectangle {
                required property int index
                width: 10
                height: root.height
                color: index % 2 ? "#f0e0d0" : "#203040"
            }
        }
    }

    Rectangle {
        z: 2
        visible: root.foregroundBar
        x: 0
        y: (root.tick * 6) % Math.max(1, root.height - 3)
        width: root.width
        height: 3
        color: "white"
    }

    Rectangle {
        z: 2
        visible: root.foregroundSpot
        x: 20 + (root.tick * 2) % Math.max(1, root.width - 28)
        y: 20 + ((root.tick / 7) * 6) % Math.max(1, root.height - 28)
        width: 8
        height: 8
        color: "white"
    }

    Repeater {
        model: root.effectCount
        delegate: Item {
            required property int index
            x: (index % root.columns) * root.cellWidth
            y: Math.floor(index / root.columns) * root.cellHeight
            width: root.cellWidth
            height: root.cellHeight

            Blur {
                anchors.fill: parent
                radius: root.radius
                frameRect: Qt.rect(0, 0, width, height)
                effectConfig: root.config
            }
        }
    }
}
