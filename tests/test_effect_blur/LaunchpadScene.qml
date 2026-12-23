import QtQuick
import Treeland
import TestBlur

Item {
    id: root
    width: 200
    height: 120

    property alias cover: cover
    property alias wrapper: wrapper
    property alias page: page

    SurfaceWrapper {
        id: wrapper
        anchors.fill: parent
    }

    LaunchpadCover {
        id: cover
        wrapper: wrapper
        output: null
    }

    // Stand-in for the transparent launcher surface above the cover.
    Rectangle {
        id: page
        x: 20
        y: 30
        width: 40
        height: 30
        color: "#80ff0000"
    }
}
