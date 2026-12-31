import QtQuick
import QtQuick.Controls

// Keyboard ▸ Menu Shortcuts…: every menu command of the desktop and the Finder with its key, and
// a way to change it (Lily Hewitt, 2026-12-31: "if someone changes a shortcut it will use theirs").
// 9.2.2 had no such place (its keys were fixed); it is laid out like that Keyboard panel's Function
// Keys… dialog: a list, one command chosen, and the buttons below it.
ShellDialog {
    id: dialog
    objectName: "menu-shortcuts-dialog"
    title: "Menu Shortcuts"
    width: 520
    required property var shortcuts
    property int chosen: -1
    property bool recording: false
    property string message: ""
    readonly property var commands: shortcuts ? shortcuts.commands : []
    readonly property var current: chosen >= 0 && chosen < commands.length ? commands[chosen] : null
    standardButtons: Dialog.Ok
    function edit() { chosen = -1; recording = false; message = ""; open() }
    function record() { if (current) { recording = true; message = "Press the keys for " + current.title + ". Escape stops."; recorder.forceActiveFocus() } }
    function take(key, modifiers) {
        const sequence = shortcuts.fromKeyEvent(key, modifiers)
        if (sequence === "") return
        recording = false
        const taken = shortcuts.conflict(current.id, sequence)
        if (taken !== "") { message = shortcuts.glyphs(sequence) + " is already " + taken + ". Choose another."; return }
        if (!shortcuts.set(current.id, sequence)) { message = "A menu key needs ⌘, ⌃ or ⌥ (a function key may be on its own)."; return }
        message = current.title + " is now " + shortcuts.label(current.id) + "."
    }
    contentItem: Column {
        spacing: 10
        Text {
            width: parent.width; wrapMode: Text.WordWrap; textFormat: Text.PlainText; font.pixelSize: 12
            text: "The keys for the desktop's and the Finder's menu commands. Choose a command, then Change… and press its new keys."
        }
        Rectangle {
            width: parent.width; height: 260; color: "white"; border.color: "#555"
            ListView {
                id: list
                objectName: "menu-shortcuts-list"
                anchors.fill: parent; anchors.margins: 1; clip: true
                model: dialog.commands
                section.property: "menu"
                section.delegate: Rectangle {
                    required property string section
                    width: list.width; height: 18; color: "#ccc"
                    Text { x: 6; anchors.verticalCenter: parent.verticalCenter; text: parent.section; font.pixelSize: 11; font.bold: true; textFormat: Text.PlainText }
                }
                ScrollBar.vertical: PlatinumScrollBar {}
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    objectName: "menu-shortcut-row-" + modelData.id
                    width: list.width; height: 18
                    color: index === dialog.chosen ? (typeof manager !== "undefined" && manager ? manager.appearance.highlightColor : "#ccccff") : "white"
                    Text { x: 18; width: parent.width - 150; anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideRight
                           text: parent.modelData.title; font.pixelSize: 12; textFormat: Text.PlainText }
                    Text { x: parent.width - 126; width: 70; anchors.verticalCenter: parent.verticalCenter
                           objectName: "menu-shortcut-key-" + parent.modelData.id
                           text: parent.modelData.label || "–"; font.pixelSize: 12; textFormat: Text.PlainText }
                    Text { x: parent.width - 52; anchors.verticalCenter: parent.verticalCenter; visible: parent.modelData.custom
                           text: "changed"; font.pixelSize: 10; color: "#555"; textFormat: Text.PlainText }
                    MouseArea { anchors.fill: parent; onClicked: { dialog.chosen = parent.index; dialog.recording = false; dialog.message = "" }
                                onDoubleClicked: dialog.record() }
                }
            }
        }
        // Takes the next key press while recording, before any window shortcut can.
        Item {
            id: recorder
            objectName: "menu-shortcuts-recorder"
            width: parent.width; height: 16
            Keys.onShortcutOverride: function(event) { if (dialog.recording) event.accepted = true }
            Keys.onPressed: function(event) {
                if (!dialog.recording) return
                event.accepted = true
                if (event.key === Qt.Key_Escape && !(event.modifiers & (Qt.MetaModifier | Qt.ControlModifier | Qt.AltModifier))) {
                    dialog.recording = false; dialog.message = ""; return
                }
                dialog.take(event.key, event.modifiers)
            }
            Text {
                objectName: "menu-shortcuts-message"
                width: parent.width; elide: Text.ElideRight; text: dialog.message; font.pixelSize: 12
                color: dialog.recording ? "#333399" : "black"; textFormat: Text.PlainText
            }
        }
        Row {
            spacing: 8
            PlatinumButton { objectName: "menu-shortcuts-change"; text: "Change…"; enabled: dialog.current !== null; onClicked: dialog.record() }
            PlatinumButton { objectName: "menu-shortcuts-none"; text: "None"; enabled: dialog.current !== null && dialog.current.sequence !== ""
                             onClicked: { dialog.shortcuts.set(dialog.current.id, ""); dialog.message = dialog.current.title + " has no key now." } }
            PlatinumButton { objectName: "menu-shortcuts-default"; text: "Default"; enabled: dialog.current !== null && dialog.current.custom
                             onClicked: { dialog.shortcuts.reset(dialog.current.id); dialog.message = "" } }
            PlatinumButton { objectName: "menu-shortcuts-restore-all"; text: "Restore All"
                             onClicked: { dialog.shortcuts.resetAll(); dialog.message = "Every command has its 9.2.2 key again." } }
        }
    }
}
