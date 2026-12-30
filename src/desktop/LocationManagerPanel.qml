import QtQuick
import QtQuick.Controls

// Location Manager, a panel of the Control Panels window, laid out as 9.2.2's (captured in the
// reference VM, 2026-12-30): Current Location at the top; Edit Locations opens the location being
// edited, its Settings with a check box each, and on the right what the chosen setting holds with
// Apply, Edit and Get Info. 9.2.2's File menu (New, Duplicate, Rename, Delete Location) is the row of
// buttons beside Edit Location, since a panel has no menus of its own here. Checking a setting
// takes its value from its control panel now; Edit opens that panel, and the value is taken again
// when you come back. Choosing a Current Location applies every setting it holds.
Item {
    id: panel
    required property var locations
    property var wifi: null
    property var audio: null
    property var appearance: null
    property var startupItems: null
    objectName: "location-manager-panel"
    readonly property string panelId: "location-manager"
    readonly property string title: "Location Manager"
    readonly property string glyph: "general"
    // Set by the Control Panels window: it, and whether this panel is the one on screen.
    property var host: null
    property bool shown: false
    readonly property bool opened: shown
    width: parent ? parent.width : 540
    implicitHeight: body.implicitHeight
    function edit() { if (host) host.show(panelId) }
    property bool editing: false
    property string edited: ""
    property string selectedKey: ""
    property bool showInfo: false
    // A setting whose control panel Edit opened: taken again when this panel is back on screen.
    property string pendingKey: ""
    property string naming: ""   // "new", "duplicate" or "rename" while the name row is open
    property string note: ""
    onShownChanged: {
        if (!shown) return
        if (audio) audio.refresh()
        if (pendingKey && edited && held(pendingKey) !== undefined) capture(edited, pendingKey)
        pendingKey = ""
    }
    readonly property var names: locations ? locations.names : []
    onNamesChanged: if (edited && names.indexOf(edited) < 0) edited = names.length ? names[0] : ""
    readonly property var editedSettings: { const revision = names; return locations && edited ? locations.settings(edited) : ({}) }
    function held(key) { return editedSettings[key] }
    readonly property var settingRows: [
        {key: "network", name: "Network", panel: "network",
         info: "The Wi-Fi network this computer joins. It must be one this computer knows (Network control panel)."},
        {key: "sound", name: "Sound Level", panel: "sound", info: "The volume of the speakers in use (Sound control panel)."},
        {key: "timezone", name: "Time Zone", panel: "date-time",
         info: "The time zone the clock shows. Changing it asks for an administrator's password."},
        {key: "extensions", name: "Extension Set", panel: "extensions-manager",
         info: "The Extensions Manager set: which programs start when you log in. It takes effect at the next login."}]
    // The current value of a setting, from its own control panel's service.
    function currentValue(key) {
        if (key === "network") {
            const joined = (wifi && wifi.networks ? wifi.networks : []).find(function(n) { return n.connected })
            return joined ? {name: joined.name} : undefined
        }
        if (key === "sound") {
            const state = audio ? audio.state : null
            const output = state && state.outputs ? state.outputs.find(function(o) { return o.name === state.defaultOutput }) : null
            return output && output.volume >= 0 ? {volume: output.volume} : undefined
        }
        if (key === "timezone") {
            const zone = appearance ? appearance.timeZone() : null
            return zone && zone.id ? {zone: zone.id} : undefined
        }
        if (key === "extensions")
            return startupItems && startupItems.selectedSet ? {set: startupItems.selectedSet} : undefined
        return undefined
    }
    function describe(key, value) {
        if (!value) return ""
        if (key === "network") return "Joins the Wi-Fi network “" + value.name + "”."
        if (key === "sound") return "Sets the sound level to " + value.volume + "%."
        if (key === "timezone") return "Sets the time zone to " + String(value.zone).replace(/_/g, " ") + "."
        if (key === "extensions") return "Uses the Extensions Manager set “" + value.set + "”."
        return ""
    }
    function capture(name, key) {
        const value = currentValue(key)
        if (value === undefined) {
            note = key === "network" ? "This computer isn't on a Wi-Fi network now." : "That setting can't be read now."
            return false
        }
        note = ""
        return locations.setSetting(name, key, value)
    }
    // Apply one setting; returns what couldn't be done, or "".
    function applySetting(key, value) {
        if (!value) return ""
        if (key === "network") {
            const network = (wifi && wifi.networks ? wifi.networks : []).find(function(n) { return n.name === value.name && n.known })
            if (!network) return "“" + value.name + "” is not in range."
            if (!network.connected) wifi.connectNetwork(network.path)
        } else if (key === "sound") {
            const state = audio ? audio.state : null
            if (!state || !state.defaultOutput) return "The sound level can't be set now."
            audio.setVolume("output", state.defaultOutput, value.volume)
        } else if (key === "timezone") {
            locations.setTimeZone(value.zone)
        } else if (key === "extensions") {
            if (!startupItems || !startupItems.selectSet(value.set)) return "The Extensions Manager set “" + value.set + "” is gone."
        }
        return ""
    }
    function switchTo(name) {
        locations.clearError()
        if (!name) { locations.setCurrent(""); note = ""; return }
        const settings = locations.settings(name)
        const problems = []
        for (const row of settingRows)
            if (settings[row.key] !== undefined) {
                const problem = applySetting(row.key, settings[row.key])
                if (problem) problems.push(problem)
            }
        locations.setCurrent(name)
        note = problems.join(" ")
    }
    function finishNaming(text) {
        let done = false
        if (naming === "new") { done = locations.create(text); if (done) edited = text }
        else if (naming === "duplicate") { done = locations.duplicate(edited, text); if (done) edited = text }
        else if (naming === "rename") { done = locations.rename(edited, text); if (done) edited = text }
        if (done) naming = ""
    }
    function startNaming(kind) {
        naming = kind
        nameField.text = kind === "new" ? "My Location" : kind === "duplicate" ? edited + " copy" : edited
        nameField.selectAll(); nameField.forceActiveFocus()
    }
    component SmallCheck: Rectangle {
        id: check
        property bool checked: false
        signal toggled()
        width: 12; height: 12; color: tap.pressed ? "#bbb" : "white"; border.color: "#333"
        Text { anchors.centerIn: parent; font.pixelSize: 11; font.bold: true; text: check.checked ? "✕" : "" }
        MouseArea { id: tap; anchors.fill: parent; anchors.margins: -4; onClicked: check.toggled() }
    }
    Column {
        id: body
        width: Math.min(parent.width, 540)
        spacing: 10
        Row {
            spacing: 8
            Text { text: "Current Location:"; font.pixelSize: 12; font.bold: true; textFormat: Text.PlainText
                   anchors.verticalCenter: parent.verticalCenter }
            PlatinumPopup {
                objectName: "location-current"
                width: 220
                choices: [{name: "None (Off)", value: ""}].concat(panel.names.map(function(n) { return {name: n, value: n} }))
                current: panel.locations ? panel.locations.current : ""
                onChosen: (value) => panel.switchTo(value)
            }
        }
        Item {
            width: disclosure.implicitWidth; height: disclosure.implicitHeight
            Row {
                id: disclosure
                spacing: 6
                Text { text: panel.editing ? "▼" : "▶"; font.pixelSize: 10; anchors.verticalCenter: parent.verticalCenter }
                Text { text: "Edit Locations"; font.pixelSize: 12; textFormat: Text.PlainText }
            }
            MouseArea {
                objectName: "location-edit-locations"
                anchors.fill: parent
                onClicked: {
                    panel.editing = !panel.editing
                    if (panel.editing && !panel.edited && panel.names.length) panel.edited = panel.locations.current || panel.names[0]
                }
            }
        }
        Rectangle { visible: panel.editing; width: parent.width; height: 2; color: "transparent"
            Rectangle { width: parent.width; height: 1; color: "#888" }
            Rectangle { y: 1; width: parent.width; height: 1; color: "white" } }
        Column {
            visible: panel.editing
            width: parent.width
            spacing: 10
            Row {
                spacing: 6
                Text { text: "Edit Location:"; font.pixelSize: 12; font.bold: true; textFormat: Text.PlainText
                       anchors.verticalCenter: parent.verticalCenter }
                PlatinumPopup {
                    objectName: "location-edited"
                    width: 150
                    enabled: panel.names.length > 0
                    choices: panel.names.map(function(n) { return {name: n, value: n} })
                    current: panel.edited
                    onChosen: (value) => { panel.edited = value; panel.selectedKey = "" }
                }
                PlatinumButton { objectName: "location-new"; text: "New…"; width: 56; height: 22; onClicked: panel.startNaming("new") }
                PlatinumButton { objectName: "location-duplicate"; text: "Duplicate…"; width: 84; height: 22
                                 enabled: panel.edited !== ""; onClicked: panel.startNaming("duplicate") }
                PlatinumButton { objectName: "location-rename"; text: "Rename…"; width: 72; height: 22
                                 enabled: panel.edited !== ""; onClicked: panel.startNaming("rename") }
                PlatinumButton { objectName: "location-delete"; text: "Delete"; width: 58; height: 22
                                 enabled: panel.edited !== ""; onClicked: panel.locations.remove(panel.edited) }
            }
            Row {
                visible: panel.naming !== ""
                spacing: 8
                Text { text: panel.naming === "rename" ? "Rename location:" : "Name new location:"; font.pixelSize: 12
                       textFormat: Text.PlainText; anchors.verticalCenter: parent.verticalCenter }
                TextField {
                    id: nameField
                    objectName: "location-name"
                    width: 180; height: 26; font.pixelSize: 12; selectByMouse: true; maximumLength: 63
                    color: "black"; background: FieldBackground {}
                    onAccepted: panel.finishNaming(text)
                }
                PlatinumButton { objectName: "location-name-save"; text: "Save"; width: 70; onClicked: panel.finishNaming(nameField.text) }
                PlatinumButton { text: "Cancel"; width: 70; onClicked: { panel.naming = ""; panel.locations.clearError() } }
            }
            Row {
                spacing: 12
                Column {
                    spacing: 2
                    Text { text: "Settings"; font.pixelSize: 11; font.bold: true; textFormat: Text.PlainText }
                    Rectangle {
                        width: 170; height: 150; color: "white"; border.color: "#555"
                        Column {
                            x: 1; y: 1; width: parent.width - 2
                            Repeater {
                                model: panel.settingRows
                                delegate: Rectangle {
                                    id: row
                                    required property var modelData
                                    objectName: "location-setting-" + modelData.key
                                    width: parent.width; height: 20
                                    color: panel.selectedKey === modelData.key
                                           ? (typeof manager !== "undefined" && manager ? manager.appearance.highlightColor : "#ccccff") : "white"
                                    SmallCheck {
                                        objectName: "location-check-" + row.modelData.key
                                        x: 6; anchors.verticalCenter: parent.verticalCenter
                                        checked: panel.held(row.modelData.key) !== undefined
                                        enabled: panel.edited !== ""
                                        onToggled: {
                                            panel.selectedKey = row.modelData.key
                                            if (checked) { panel.locations.setSetting(panel.edited, row.modelData.key, null); panel.note = "" }
                                            else panel.capture(panel.edited, row.modelData.key)
                                        }
                                    }
                                    Text { x: 24; anchors.verticalCenter: parent.verticalCenter; text: row.modelData.name
                                           font.pixelSize: 12; textFormat: Text.PlainText; color: panel.edited ? "black" : "#888" }
                                    MouseArea { x: 22; width: parent.width - 22; height: parent.height
                                                onClicked: { panel.selectedKey = row.modelData.key; panel.showInfo = false } }
                                }
                            }
                        }
                    }
                }
                Rectangle {
                    width: body.width - 170 - 12; height: 166; color: "transparent"; border.color: "#888"
                    readonly property var row: panel.settingRows.find(function(r) { return r.key === panel.selectedKey }) || null
                    Text {
                        objectName: "location-setting-info"
                        x: 8; y: 8; width: parent.width - 16; wrapMode: Text.Wrap; font.pixelSize: 12; textFormat: Text.PlainText
                        text: !parent.row ? "To view the current values for a setting, select it in the list.\n\n"
                                            + "To find out how to adjust a specific setting, select it and click the “Get Info” button."
                              : panel.showInfo ? parent.row.info
                              : panel.held(parent.row.key) !== undefined ? panel.describe(parent.row.key, panel.held(parent.row.key))
                              : parent.row.name + " is not part of this location. Check it to use its setting now."
                    }
                    Row {
                        anchors.right: parent.right; anchors.rightMargin: 8; anchors.bottom: parent.bottom; anchors.bottomMargin: 8
                        spacing: 8
                        PlatinumButton {
                            objectName: "location-apply"; text: "Apply"; width: 64; height: 22
                            enabled: Boolean(parent.parent.row) && panel.held(panel.selectedKey) !== undefined
                            onClicked: panel.note = panel.applySetting(panel.selectedKey, panel.held(panel.selectedKey))
                        }
                        PlatinumButton {
                            objectName: "location-edit"; text: "Edit"; width: 64; height: 22
                            enabled: Boolean(parent.parent.row)
                            onClicked: {
                                panel.pendingKey = panel.selectedKey
                                if (typeof desktop !== "undefined" && desktop) desktop.dispatchShellCommand(parent.parent.row.panel, null)
                            }
                        }
                        PlatinumButton {
                            objectName: "location-get-info"; text: "Get Info"; width: 72; height: 22
                            enabled: Boolean(parent.parent.row)
                            onClicked: panel.showInfo = !panel.showInfo
                        }
                    }
                }
            }
        }
        Text {
            objectName: "location-message"
            width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 11; textFormat: Text.PlainText
            color: panel.locations && panel.locations.error ? "#8b1010" : "#333"
            text: panel.locations && panel.locations.error ? panel.locations.error
                  : panel.note ? panel.note
                  : !panel.names.length ? "Click Edit Locations, then New… to save this computer's settings as a location."
                  : ""
        }
    }
}
