import QtQuick
import QtQuick.Controls

// Startup Disk, a panel of the Control Panels window, laid out as 9.2.2's (captured in the reference
// VM, 2026-12-30): a line asking for the system to start up from, a list of them with Name and
// Version, then the Help button and Restart. Here the systems are systemd-boot's entries
// (StartupDisk); clicking one makes it the startup disk, which asks for an administrator's
// password, as 9.2.2 changed it at once. Restart restarts the computer into it.
Item {
    id: panel
    required property var disk
    property var sessionManager: null
    objectName: "startup-disk-panel"
    readonly property string panelId: "startup-disk"
    readonly property string title: "Startup Disk"
    readonly property string glyph: "computer"
    // Set by the Control Panels window: it, and whether this panel is the one on screen.
    property var host: null
    property bool shown: false
    readonly property bool opened: shown
    width: parent ? parent.width : 540
    implicitHeight: body.implicitHeight
    function edit() { if (host) host.show(panelId) }
    onShownChanged: if (shown && disk) disk.refresh()
    readonly property var entries: disk ? disk.entries : []
    readonly property color highlight: typeof manager !== "undefined" && manager ? manager.appearance.highlightColor : "#ccccff"
    Column {
        id: body
        width: Math.min(parent.width, 540)
        spacing: 12
        Text {
            text: "Select the system to start up your computer:"
            font.pixelSize: 13; font.bold: true; textFormat: Text.PlainText
        }
        Rectangle {
            id: table
            width: parent.width; height: 140; color: "white"; border.color: "#555"
            readonly property real versionWidth: 160
            readonly property real nameWidth: width - 2 - versionWidth
            Row {
                id: heading
                x: 1; y: 1; height: 18
                Repeater {
                    model: [{title: "Name", width: table.nameWidth}, {title: "Version", width: table.versionWidth}]
                    delegate: Rectangle {
                        required property var modelData
                        required property int index
                        width: modelData.width; height: heading.height
                        // 9.2.2 shades the column the list is sorted by (Name).
                        color: index === 0 ? "#aaa" : "#ccc"
                        Rectangle { x: 0; y: parent.height - 1; width: parent.width; height: 1; color: "#888" }
                        Rectangle { visible: index > 0; x: 0; y: 2; width: 1; height: parent.height - 4; color: "#888" }
                        Text { x: index === 0 ? 40 : 6; anchors.verticalCenter: parent.verticalCenter; text: modelData.title
                               font.pixelSize: 11; textFormat: Text.PlainText }
                    }
                }
            }
            ListView {
                id: list
                objectName: "startup-disk-list"
                x: 1; y: heading.height + 1; width: parent.width - 2; height: parent.height - y - 1; clip: true
                model: panel.entries
                interactive: contentHeight > height
                ScrollBar.vertical: PlatinumScrollBar {}
                delegate: Item {
                    id: row
                    required property var modelData
                    objectName: "startup-disk-entry-" + modelData.id
                    width: list.width; height: 20
                    readonly property bool chosen: Boolean(modelData["default"])
                    Rectangle { x: 0; y: parent.height - 1; width: parent.width; height: 1; color: "#eee" }
                    // A small hard disk, our own drawing, as 9.2.2 drew each disk's icon beside its name.
                    Item {
                        x: 18; width: 16; height: 12; anchors.verticalCenter: parent.verticalCenter
                        Rectangle { y: 3; width: 16; height: 8; radius: 2; color: "#bbb"; border.color: "#333" }
                        Rectangle { x: 11; y: 6; width: 2; height: 2; color: row.modelData.current ? "#2a2" : "#555" }
                    }
                    Rectangle {
                        x: 38; width: name.implicitWidth + 6; height: 16; anchors.verticalCenter: parent.verticalCenter
                        color: row.chosen ? panel.highlight : "transparent"
                        Text {
                            id: name
                            x: 3; anchors.verticalCenter: parent.verticalCenter
                            width: Math.min(implicitWidth, table.nameWidth - 50); elide: Text.ElideRight
                            text: row.modelData.title; font.pixelSize: 12; textFormat: Text.PlainText
                        }
                    }
                    Text {
                        x: table.nameWidth + 6; width: table.versionWidth - 10
                        anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideRight
                        text: row.modelData.version || "–"; font.pixelSize: 12; textFormat: Text.PlainText
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: Boolean(panel.disk) && !panel.disk.changing
                        onClicked: panel.disk.setDefault(row.modelData.id)
                    }
                }
                Text {
                    visible: list.count === 0
                    anchors.centerIn: parent; width: parent.width - 20; horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap; color: "#666"; font.pixelSize: 12; textFormat: Text.PlainText
                    text: panel.disk && !panel.disk.available ? "Startup Disk is not installed on this computer."
                          : "No systems were found on the boot menu."
                }
            }
        }
        Item {
            width: parent.width; height: 26
            // 9.2.2's Help button: a question mark in a rounded square.
            Rectangle {
                objectName: "startup-disk-help"
                width: 22; height: 22; radius: 4; anchors.verticalCenter: parent.verticalCenter
                color: helpTap.pressed ? "#999" : "#ddd"; border.color: "#333"
                Text { anchors.centerIn: parent; text: "?"; font.pixelSize: 14; font.bold: true }
                MouseArea { id: helpTap; anchors.fill: parent
                            onClicked: if (typeof desktop !== "undefined" && desktop) desktop.showHelp("startup-disk") }
            }
            Text {
                objectName: "startup-disk-message"
                x: 32; width: parent.width - 32 - 100; anchors.verticalCenter: parent.verticalCenter
                wrapMode: Text.Wrap; font.pixelSize: 11; textFormat: Text.PlainText
                color: panel.disk && panel.disk.error ? "#8b1010" : "#333"
                text: !panel.disk ? "" : panel.disk.error ? panel.disk.error
                      : panel.disk.changing ? "Changing the startup disk…" : ""
            }
            PlatinumButton {
                objectName: "startup-disk-restart"
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                text: "Restart"; width: 90
                enabled: Boolean(panel.sessionManager) && panel.sessionManager.powerAvailable
                         && Boolean(panel.disk) && !panel.disk.changing
                onClicked: panel.sessionManager.restartComputer()
            }
        }
    }
}
