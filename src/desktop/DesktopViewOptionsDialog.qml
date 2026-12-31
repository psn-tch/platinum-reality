import QtQuick
import QtQuick.Controls

// View ▸ View Options… with the desktop in front, as 9.2.2's “Desktop View Options” (Lily Hewitt's VM,
// 2026-12-31): the desktop's name and whether it follows the Standard views, its icon arrangement and size,
// Set to Standard Views, then Cancel and OK. Nothing changes until OK.
ShellDialog {
    id: dialog
    objectName: "desktop-view-options"
    title: "Desktop View Options"
    width: 460
    required property var preferences
    property string personalFolder: ""
    property var options: ({})
    property bool standard: true
    standardButtons: Dialog.Ok | Dialog.Cancel
    function edit() {
        const view = preferences.desktopView
        standard = view.standard === true
        options = preferences.checkedView("icon", view)
        open()
    }
    contentItem: Column {
        spacing: 12
        Row {
            spacing: 12
            // The desktop, as 9.2.2 draws it here: a framed patch of desktop colour.
            Rectangle {
                width: 32; height: 26; color: "#6464b4"; border.color: "black"
                Rectangle { x: 1; y: 1; width: parent.width - 2; height: 1; color: "#9a9ad8" }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                Text { text: "Desktop"; textFormat: Text.PlainText; font.pixelSize: 12 }
                Text {
                    objectName: "desktop-view-options-views"
                    text: "<b>Views:</b> " + (dialog.standard ? "Standard" : "Custom")
                    textFormat: Text.StyledText; font.pixelSize: 12
                }
            }
        }
        ViewOptionsBody {
            id: body
            objectName: "desktop-view-options-body"
            width: dialog.availableWidth
            kind: "icon"
            personalFolder: dialog.personalFolder
            options: dialog.options
            onEdited: function(options) { dialog.options = options; dialog.standard = false }
        }
        Row {
            spacing: 10
            PlatinumButton {
                objectName: "desktop-view-options-standard"
                text: "Set to Standard Views"
                enabled: !dialog.standard
                onClicked: { dialog.standard = true; dialog.options = dialog.preferences.standardView("icon") }
            }
            Text { text: "Use options from Preferences"; textFormat: Text.PlainText; font.pixelSize: 11
                   color: dialog.standard ? "#888" : "black"; anchors.verticalCenter: parent.verticalCenter }
        }
    }
    // Its icons are drawn once they can be seen.
    onOpened: { body.visible = false; body.visible = true }
    onAccepted: {
        if (standard) preferences.setDesktopStandard()
        else preferences.setDesktopView(options)
    }
}
