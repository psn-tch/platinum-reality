import QtQuick
import QtQuick.Controls

// The options of one view, as 9.2.2's View Options and Preferences ▸ Views draw them (Lily Hewitt's VM,
// 2026-12-31): for icons and buttons, the arrangement (None, Always snap to grid, Keep arranged by…) and
// the size; for a list, relative dates, folder sizes, the icon size and the columns shown.
// `options` is FinderPreferences.checkedView's map; every change is a new map through edited().
Column {
    id: body
    property string kind: "icon"
    property var options: ({})
    property string personalFolder: ""
    signal edited(var options)
    spacing: 10
    width: 400
    readonly property string noun: kind === "button" ? "Button" : "Icon"
    function put(key, value) {
        const next = Object.assign({}, options)
        next[key] = value
        edited(next)
    }
    function withColumn(key, value) {
        const columns = Object.assign({}, options.columns || {})
        columns[key] = value
        put("columns", columns)
    }
    readonly property var orders: [
        {name: "by Name", value: "name"}, {name: "by Date Modified", value: "modified"},
        {name: "by Date Created", value: "created"}, {name: "by Size", value: "size"},
        {name: "by Kind", value: "kind"}, {name: "by Label", value: "label"}]

    // Icons and buttons.
    PlatinumGroup {
        visible: body.kind !== "list"
        width: body.width
        title: body.noun + " View Options"
        Column {
            spacing: 8
            Text { text: body.noun + " Arrangement:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true }
            Column {
                leftPadding: 30; spacing: 6
                PlatinumRadioButton {
                    objectName: "view-options-arrange-none"; autoExclusive: false; text: "None"
                    checked: body.options.arrangement === "none"; onClicked: body.put("arrangement", "none")
                }
                PlatinumRadioButton {
                    objectName: "view-options-arrange-grid"; autoExclusive: false; text: "Always snap to grid"
                    checked: body.options.arrangement === "grid"; onClicked: body.put("arrangement", "grid")
                }
                Row {
                    spacing: 6
                    PlatinumRadioButton {
                        objectName: "view-options-arrange-keep"; autoExclusive: false; text: "Keep arranged:"
                        checked: body.options.arrangement === "keep"; onClicked: body.put("arrangement", "keep")
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    PlatinumPopup {
                        objectName: "view-options-keep-by"
                        implicitWidth: 150
                        enabled: body.options.arrangement === "keep"
                        choices: body.orders
                        current: body.options.keepBy || "name"
                        onChosen: function(value) { body.put("keepBy", value) }
                    }
                }
            }
            Row {
                spacing: 18
                Text { text: body.noun + " Size:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true
                       anchors.bottom: parent.bottom; anchors.bottomMargin: 2 }
                Repeater {
                    model: [{value: "small", size: 16}, {value: "large", size: 32}]
                    Column {
                        required property var modelData
                        spacing: 4
                        Item {
                            width: 34; height: 36
                            DesktopIcon {
                                anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom
                                kind: "application"; personalFolder: body.personalFolder
                                scale: modelData.size / 32; transformOrigin: Item.Bottom
                            }
                        }
                        PlatinumRadioButton {
                            objectName: "view-options-size-" + modelData.value
                            anchors.horizontalCenter: parent.horizontalCenter
                            autoExclusive: false; text: ""
                            checked: body.options.size === modelData.value; onClicked: body.put("size", modelData.value)
                        }
                    }
                }
            }
        }
    }

    // A list.
    PlatinumGroup {
        visible: body.kind === "list"
        width: body.width
        title: "List View Options"
        Row {
            spacing: 24
            Column {
                spacing: 6
                PlatinumCheckBox {
                    height: 20
                    objectName: "view-options-relative-date"; text: "Use relative date"
                    checked: body.options.relativeDate === true; onClicked: body.put("relativeDate", checked)
                }
                PlatinumCheckBox {
                    height: 20
                    objectName: "view-options-folder-sizes"; text: "Calculate folder sizes"
                    checked: body.options.folderSizes === true; onClicked: body.put("folderSizes", checked)
                }
                Item { width: 1; height: 8 }
                Text { text: "Icon Size:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true }
                Row {
                    spacing: 18
                    Repeater {
                        model: [{value: "small", size: 12}, {value: "medium", size: 16}, {value: "large", size: 32}]
                        Column {
                            required property var modelData
                            spacing: 4
                            Item {
                                width: 34; height: 36
                                DesktopIcon {
                                    anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom
                                    kind: "application"; personalFolder: body.personalFolder
                                    scale: modelData.size / 32; transformOrigin: Item.Bottom
                                }
                            }
                            PlatinumRadioButton {
                                objectName: "view-options-list-size-" + modelData.value
                                anchors.horizontalCenter: parent.horizontalCenter
                                autoExclusive: false; text: ""
                                checked: body.options.iconSize === modelData.value
                                onClicked: body.put("iconSize", modelData.value)
                            }
                        }
                    }
                }
            }
            Column {
                spacing: 4
                Text { text: "Show Columns:"; textFormat: Text.PlainText; font.pixelSize: 12; font.bold: true }
                Repeater {
                    model: [{key: "modified", name: "Date Modified"}, {key: "created", name: "Date Created"},
                            {key: "size", name: "Size"}, {key: "kind", name: "Kind"}, {key: "label", name: "Label"},
                            {key: "comments", name: "Comments"}, {key: "version", name: "Version"}]
                    PlatinumCheckBox {
                        required property var modelData
                        height: 18
                        objectName: "view-options-column-" + modelData.key
                        text: modelData.name
                        checked: Boolean(body.options.columns && body.options.columns[modelData.key])
                        onClicked: body.withColumn(modelData.key, checked)
                    }
                }
            }
        }
    }
}
