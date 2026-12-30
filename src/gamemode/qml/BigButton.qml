import QtQuick

// 9.2.2's push button (src/desktop/PlatinumButton.qml) at Game Mode's size, with the default
// ring for the button the controller is on. A (or Return) presses the selected button.
Item {
    id: button
    property real u: 2
    property string text: ""
    property bool selected: false
    property bool down: false
    signal clicked()
    readonly property int line: Math.max(1, Math.round(u))
    implicitWidth: Math.max(86 * u, label.implicitWidth + 28 * u)
    implicitHeight: 28 * u
    Rectangle {
        anchors.fill: parent; radius: 3 * button.u
        border.color: "black"; border.width: button.line
        color: button.down || mouse.pressed ? "#666" : "#ddd"
        Rectangle { x: 2 * button.line; y: button.line; width: parent.width - 4 * button.line; height: button.line; color: button.down || mouse.pressed ? "#444" : "white" }
        Rectangle { x: button.line; y: 2 * button.line; width: button.line; height: parent.height - 4 * button.line; color: button.down || mouse.pressed ? "#444" : "white" }
        Rectangle { x: 2 * button.line; y: parent.height - 3 * button.line; width: parent.width - 4 * button.line; height: button.line; color: "#aaa" }
        Rectangle { x: parent.width - 3 * button.line; y: 2 * button.line; width: button.line; height: parent.height - 4 * button.line; color: "#aaa" }
        Rectangle { x: 2 * button.line; y: parent.height - 2 * button.line; width: parent.width - 3 * button.line; height: button.line; color: "#777" }
        Rectangle { x: parent.width - 2 * button.line; y: 2 * button.line; width: button.line; height: parent.height - 3 * button.line; color: "#777" }
    }
    Rectangle {
        visible: button.selected
        x: -3 * button.u - button.line; y: x; width: parent.width - 2 * x; height: parent.height - 2 * y
        radius: 5 * button.u; color: "transparent"; border.color: "black"; border.width: 2 * button.line
    }
    Text {
        id: label
        anchors.centerIn: parent
        text: button.text; textFormat: Text.PlainText
        font.family: gameMode.fontFamily; font.pixelSize: 13 * button.u
        color: button.down || mouse.pressed ? "white" : "#111"
    }
    MouseArea { id: mouse; anchors.fill: parent; onClicked: button.clicked() }
}
