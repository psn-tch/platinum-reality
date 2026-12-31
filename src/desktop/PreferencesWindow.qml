import QtQuick
import QtQuick.Controls

// Edit ▸ Preferences…, the 9.2.2 Finder's (Lily Hewitt's VM, 2026-12-31): one window with three folder tabs.
// General: Simple Finder, spring-loaded folders and their delay, grid spacing. Views: the Standard views,
// which every folder set to Standard uses. Labels: the seven labels' names. Each change is saved at once,
// for the desktop and every Finder window (FinderPreferences).
DesktopWindow {
    id: window
    objectName: "finder-preferences-window"
    title: "Preferences"
    width: 440; height: 400
    required property var preferences
    property string personalFolder: ""
    property int tab: 0
    property string viewKind: "icon"
    readonly property var tabNames: ["General", "Views", "Labels"]
    readonly property var labelColors: ["#ff6403", "#dd0907", "#f20884", "#02abea", "#0000d3", "#006411", "#562c05"]
    function show(index) { if (index !== undefined) tab = index; open() }

    // 9.2.2's folder tabs: slanted sides, the chosen one joined to the page below.
    component FolderTab: Item {
        id: folderTab
        required property int index
        required property string modelData
        readonly property bool chosen: window.tab === index
        objectName: "finder-preferences-tab-" + modelData.toLowerCase()
        width: label.implicitWidth + 34; height: 24
        Canvas {
            id: tabCanvas
            anchors.fill: parent
            onPaint: {
                const c = getContext("2d"); c.reset()
                c.fillStyle = folderTab.chosen ? "#ddd" : "#ccc"
                c.beginPath(); c.moveTo(0.5, height); c.lineTo(8.5, 1.5); c.lineTo(width - 8.5, 1.5)
                c.lineTo(width - 0.5, height); c.closePath(); c.fill()
                c.strokeStyle = "black"; c.beginPath(); c.moveTo(0.5, height); c.lineTo(8.5, 1.5)
                c.lineTo(width - 8.5, 1.5); c.lineTo(width - 0.5, height); c.stroke()
                c.strokeStyle = "white"; c.beginPath(); c.moveTo(2.5, height - 1); c.lineTo(9.5, 2.5)
                c.lineTo(width - 9.5, 2.5); c.stroke()
            }
            onAvailableChanged: if (available) requestPaint()
            Connections { target: window; function onTabChanged() { tabCanvas.requestPaint() } }
        }
        Text {
            id: label
            anchors.centerIn: parent; anchors.verticalCenterOffset: 1
            text: folderTab.modelData; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: folderTab.chosen
        }
        MouseArea {
            anchors.fill: parent
            onPressed: if (typeof manager !== "undefined" && manager && manager.interfaceSounds) manager.interfaceSounds.play("tabp")
            onClicked: window.tab = folderTab.index
        }
    }

    Item {
        anchors.fill: parent
        Row {
            id: tabs
            x: 10; y: 8; spacing: -6
            Repeater { model: window.tabNames; FolderTab {} }
        }
        // The page under the tabs.
        Rectangle {
            id: page
            x: 8; y: tabs.y + tabs.height - 1; width: parent.width - 16; height: parent.height - y - 10
            color: "#ddd"; border.color: "black"
            Rectangle { x: 1; y: 1; width: parent.width - 2; height: 1; color: "white" }
            Rectangle { x: 1; y: 1; width: 1; height: parent.height - 2; color: "white" }

            // General.
            Column {
                visible: window.tab === 0
                x: 18; y: 16; width: page.width - 36; spacing: 12
                Column {
                    spacing: 2
                    PlatinumCheckBox {
                        objectName: "finder-preferences-simple"; text: "Simple Finder"; font.bold: true
                        checked: window.preferences.simpleFinder
                        onClicked: window.preferences.simpleFinder = checked
                    }
                    Text { leftPadding: 22; text: "Provides only the essential features and commands"
                           textFormat: Text.PlainText; font.pixelSize: 11 }
                }
                PlatinumGroup {
                    width: parent.width
                    Column {
                        spacing: 8
                        PlatinumCheckBox {
                            objectName: "finder-preferences-spring"; text: "Spring-loaded folders"; font.bold: true
                            checked: window.preferences.springLoaded
                            onClicked: window.preferences.springLoaded = checked
                        }
                        Row {
                            spacing: 14
                            enabled: window.preferences.springLoaded
                            Text { text: "Delay before opening"; textFormat: Text.PlainText; font.pixelSize: 11
                                   color: parent.enabled ? "black" : "#888" }
                            PlatinumSlider {
                                objectName: "finder-preferences-spring-delay"
                                width: 160; from: 0; to: 4; stepSize: 1; snapMode: Slider.SnapAlways
                                tickCount: 5; tickLabels: ["Short", "", "Medium", "", "Long"]
                                value: window.preferences.springDelay
                                onMoved: window.preferences.springDelay = Math.round(value)
                            }
                        }
                    }
                }
                Row {
                    spacing: 12
                    Text { text: "Grid Spacing:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true }
                    Column {
                        spacing: 6
                        PlatinumRadioButton {
                            objectName: "finder-preferences-grid-tight"; autoExclusive: false; text: "Tight (more items)"
                            checked: window.preferences.gridSpacing === "tight"
                            onClicked: window.preferences.gridSpacing = "tight"
                        }
                        PlatinumRadioButton {
                            objectName: "finder-preferences-grid-wide"; autoExclusive: false; text: "Wide (neater arrangement)"
                            checked: window.preferences.gridSpacing === "wide"
                            onClicked: window.preferences.gridSpacing = "wide"
                        }
                    }
                }
            }

            // Views: the Standard views.
            Column {
                visible: window.tab === 1
                x: 14; y: 12; width: page.width - 28; spacing: 10
                Row {
                    spacing: 8
                    Text { text: "Standard View Options for:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true
                           anchors.verticalCenter: parent.verticalCenter }
                    PlatinumPopup {
                        objectName: "finder-preferences-view-kind"
                        implicitWidth: 100
                        choices: [{name: "Icon", value: "icon"}, {name: "Button", value: "button"}, {name: "List", value: "list"}]
                        current: window.viewKind
                        onChosen: function(value) { window.viewKind = value }
                    }
                }
                ViewOptionsBody {
                    objectName: "finder-preferences-view-options"
                    width: parent.width
                    kind: window.viewKind
                    personalFolder: window.personalFolder
                    options: (window.preferences.revision, window.preferences.standardView(window.viewKind))
                    onEdited: function(options) { window.preferences.setStandardView(window.viewKind, options) }
                }
                Text {
                    width: parent.width; wrapMode: Text.WordWrap; textFormat: Text.PlainText; font.pixelSize: 11
                    text: "Changes are applied to all folders that are set to Standard views. Other folders are not affected."
                }
            }

            // Labels: names beside their colours.
            Column {
                visible: window.tab === 2
                x: 70; y: 18; spacing: 10
                Repeater {
                    model: 7
                    Row {
                        required property int index
                        spacing: 8
                        Rectangle {
                            width: 28; height: 16; color: window.labelColors[index]; border.color: "black"
                            Rectangle { x: 1; y: 1; width: parent.width - 2; height: 1; color: Qt.lighter(parent.color, 1.4) }
                        }
                        TextField {
                            objectName: "finder-preferences-label-" + (index + 1)
                            width: 182; height: 18; font.pixelSize: 11; color: "black"; selectByMouse: true
                            maximumLength: 31; padding: 2
                            text: window.preferences.labelNames[index]
                            background: FieldBackground {}
                            onEditingFinished: window.preferences.setLabelName(index + 1, text)
                        }
                    }
                }
            }
        }
    }
}
