pragma Singleton
import QtQuick

QtObject {
    property QtObject config: QtObject {
        property bool animationLaunchpadCover: true
        property bool effectBackground: true
        property int blurStrength: 16
        property real blurAmount: 0.6
        property real blurMultiplier: 0.0
        property bool glassEnabled: false
        property real glassSaturation: 0.0
        property real glassSpecular: 0.0
        property real glassBezel: 30
        property real glassThickness: 30
        property real glassProfilePower: 2.0
    }
    property var lastOutput: null
    property bool lastMapped: false
    property int calls: 0

    function setLaunchpadMapped(output, mapped) {
        lastOutput = output
        lastMapped = mapped
        calls += 1
    }
}
