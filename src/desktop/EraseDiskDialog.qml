import QtQuick
import QtQuick.Controls

// Special ▸ Erase Disk…, as the 9.2.2 Finder's (Lily Hewitt's VM, 2026-12-31): "Completely erase disk named
// “Name” (model)?", the new volume's name and format, and Cancel as the default button. Erasing asks for an
// administrator's password every time (docs/erase-disk.md); the disk was described by EraseDisk first.
ShellDialog {
    id: dialog
    objectName: "erase-disk-dialog"
    title: "Erase Disk"
    width: 420
    required property var eraser
    property string personalFolder: ""
    property string format: ""
    readonly property var disk: eraser ? eraser.disk : ({})
    cancelIsDefault: true
    standardButtons: Dialog.Ok | Dialog.Cancel
    acceptEnabled: nameField.text.trim() !== "" && format !== "" && eraser && !eraser.erasing
    function ask() {
        nameField.text = disk.name || ""
        format = disk.current || ""
        open()
        nameField.selectAll()
        nameField.forceActiveFocus()
    }
    Component.onCompleted: standardButton(Dialog.Ok).text = "Erase"
    contentItem: Column {
        spacing: 16
        Row {
            spacing: 14
            DesktopIcon { kind: "disk"; personalFolder: dialog.personalFolder }
            Text {
                objectName: "erase-disk-question"
                width: dialog.availableWidth - 48
                text: "Completely erase disk named\n“" + (dialog.disk.name || "") + "”" +
                      (dialog.disk.model ? " (" + dialog.disk.model + ")" : "") + "?"
                textFormat: Text.PlainText; wrapMode: Text.WordWrap; font.pixelSize: 12; font.bold: true
            }
        }
        Grid {
            columns: 2; columnSpacing: 10; rowSpacing: 12
            verticalItemAlignment: Grid.AlignVCenter
            leftPadding: 48
            Text { text: "Name:"; textFormat: Text.PlainText; font.pixelSize: 12 }
            TextField {
                id: nameField
                objectName: "erase-disk-name"
                width: 246; font.pixelSize: 12; color: "black"; selectByMouse: true
                maximumLength: 255
                background: FieldBackground {}
            }
            Text { text: "Format:"; textFormat: Text.PlainText; font.pixelSize: 12 }
            PlatinumPopup {
                objectName: "erase-disk-format"
                implicitWidth: 246
                choices: (dialog.disk.formats || []).map(function(f) { return {name: f.title, value: f.id} })
                current: dialog.format
                onChosen: function(value) { dialog.format = value }
            }
        }
    }
    onAccepted: eraser.erase(format, nameField.text)
}
