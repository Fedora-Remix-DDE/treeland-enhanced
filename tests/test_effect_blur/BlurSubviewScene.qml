import QtQuick
import TestBlur

Item {
    id: root
    width: 200
    height: 120

    property alias blur: blur
    property alias config: config
    property int tick: 0
    property int movingX: 40
    property int movingY: 50
    property bool movingInFront: false

    QtObject {
        id: config
        property bool effectBackground: true
        property int blurStrength: 60
        property real blurAmount: 0.6
        property real blurMultiplier: 0.0
        property bool glassEnabled: false
        property real glassSaturation: 0.0
        property real glassSpecular: 0.0
        property real glassBezel: 30
        property real glassThickness: 30
        property real glassProfilePower: 2.0
    }

    Rectangle {
        anchors.fill: parent
        z: -3
        color: "#102030"
    }

    Row {
        z: -2
        spacing: 0
        Repeater {
            model: Math.ceil(root.width / 10)
            Rectangle {
                required property int index
                width: 10
                height: root.height
                color: index % 2 ? "#f0e0d0" : "#203040"
            }
        }
    }

    Rectangle {
        x: root.movingX + (root.tick % 4)
        y: root.movingY
        width: 8
        height: 8
        z: root.movingInFront ? 1 : -2
        color: "white"
    }

    Item {
        x: 50
        y: 30
        width: 100
        height: 60

        Blur {
            id: blur
            anchors.fill: parent
            frameRect: Qt.rect(0, 0, width, height)
            effectConfig: config
        }
    }
}
