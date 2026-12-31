import QtQuick
import QtQuick.Controls

// File ▸ Page Setup…, as the 9.2.2 Finder's (LaserWriter 8's Page Attributes): paper, orientation
// and scale for what this desktop prints (PrintService keeps them).
ShellDialog {
    id: dialog
    objectName: "page-setup-dialog"
    title: "Page Setup"
    width: 380
    required property var printing
    property string paper: "US Letter"
    property string orientation: "portrait"
    property int pageScale: 100
    standardButtons: Dialog.Ok | Dialog.Cancel
    function edit() {
        paper = printing.paper; orientation = printing.orientation; pageScale = printing.scale
        scaleField.text = String(pageScale)
        open()
    }
    contentItem: Grid {
        columns: 2; columnSpacing: 10; rowSpacing: 12
        verticalItemAlignment: Grid.AlignVCenter
        Text { text: "Paper:"; textFormat: Text.PlainText; font.pixelSize: 12 }
        PlatinumPopup {
            objectName: "page-setup-paper"
            implicitWidth: 200
            choices: dialog.printing ? dialog.printing.papers.map(function(p) { return {name: p} }) : []
            current: dialog.paper
            onChosen: function(value) { dialog.paper = value }
        }
        Text { text: "Orientation:"; textFormat: Text.PlainText; font.pixelSize: 12 }
        Row {
            spacing: 14
            PlatinumRadioButton {
                objectName: "page-setup-portrait"; autoExclusive: false; text: "Portrait"
                checked: dialog.orientation === "portrait"; onClicked: dialog.orientation = "portrait"
            }
            PlatinumRadioButton {
                objectName: "page-setup-landscape"; autoExclusive: false; text: "Landscape"
                checked: dialog.orientation === "landscape"; onClicked: dialog.orientation = "landscape"
            }
        }
        Text { text: "Scale:"; textFormat: Text.PlainText; font.pixelSize: 12 }
        Row {
            spacing: 4
            TextField {
                id: scaleField
                objectName: "page-setup-scale"
                width: 52; font.pixelSize: 12; color: "black"; selectByMouse: true
                validator: IntValidator { bottom: 25; top: 400 }
                background: FieldBackground {}
                onTextEdited: if (acceptableInput) dialog.pageScale = parseInt(text)
            }
            Text { text: "%"; textFormat: Text.PlainText; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
        }
    }
    onAccepted: printing.setPageSetup(paper, orientation, pageScale)
}
