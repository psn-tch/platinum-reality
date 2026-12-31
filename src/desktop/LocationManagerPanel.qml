import QtQuick
import QtQuick.Controls

// Location Manager, a panel of the Control Panels window, laid out as 9.2.2's (captured in the
// reference VM, 2026-12-30): Current Location at the top; Edit Locations opens the location being
// edited, its Settings with a check box each, and on the right what the chosen setting holds with
// Apply, Edit and Get Info. 9.2.2's File menu (New, Duplicate, Rename, Delete Location) is the row of
// buttons beside Edit Location, since a panel has no menus of its own here. Checking a setting
// takes its value from its control panel now; Edit opens that panel, and the value is taken again
// when you come back. Choosing a Current Location applies every setting it holds.
// Auto-Open Items has no control panel: checking it, or Edit, shows 9.2.2's Auto-Open Items dialog
// here (captured in the reference VM, 2026-12-31), a list to browse beside the items chosen.
Item {
    id: panel
    required property var locations
    property var wifi: null
    property var audio: null
    property var appearance: null
    property var startupItems: null
    // Opens and finds items (the manager's openItem, folderItems, itemPlace and workspace).
    property var files: null
    objectName: "location-manager-panel"
    readonly property string panelId: "location-manager"
    readonly property string title: "Location Manager"
    readonly property string glyph: "general"
    readonly property string heading: choosing ? "Auto-Open Items" : ""
    // Set by the Control Panels window: it, and whether this panel is the one on screen.
    property var host: null
    property bool shown: false
    readonly property bool opened: shown
    width: parent ? parent.width : 540
    implicitHeight: choosing ? chooser.implicitHeight : body.implicitHeight
    function edit() { if (host) host.show(panelId) }
    property bool editing: false
    property string edited: ""
    property string selectedKey: ""
    property bool showInfo: false
    // A setting whose control panel Edit opened: taken again when this panel is back on screen.
    property string pendingKey: ""
    property string naming: ""   // "new", "duplicate" or "rename" while the name row is open
    property string note: ""
    // The Auto-Open Items dialog: the location it is for, the items chosen, and the folder shown and
    // the item selected in it.
    property bool choosing: false
    property string choosingFor: ""
    property var chosenItems: []
    property int chosenIndex: -1
    property string browsing: ""
    property var browsed: null
    property var folderEntries: []
    onShownChanged: {
        if (!shown && choosing) finishChoosing(false)
        if (!shown) return
        if (audio) audio.refresh()
        if (pendingKey && edited && held(pendingKey) !== undefined) capture(edited, pendingKey)
        pendingKey = ""
    }
    readonly property var names: locations ? locations.names : []
    onNamesChanged: if (edited && names.indexOf(edited) < 0) edited = names.length ? names[0] : ""
    readonly property var editedSettings: { const revision = names; return locations && edited ? locations.settings(edited) : ({}) }
    function held(key) { return editedSettings[key] }
    // In 9.2.2's order (alphabetical, Network standing for its AppleTalk & TCP/IP).
    readonly property var settingRows: [
        {key: "network", name: "Network", panel: "network",
         info: "The Wi-Fi network this computer joins. It must be one this computer knows (Network control panel)."},
        {key: "autoopen", name: "Auto-Open Items", panel: "",
         info: "Use Auto-Open Items to select programs, documents, folders or disks to open automatically when you "
               + "change to a location. Use the dialog box that appears to specify the items to open."},
        {key: "extensions", name: "Extension Set", panel: "extensions-manager",
         info: "The Extensions Manager set: which programs start when you log in. It takes effect at the next login."},
        {key: "sound", name: "Sound Level", panel: "sound", info: "The volume of the speakers in use (Sound control panel)."},
        {key: "timezone", name: "Time Zone", panel: "date-time",
         info: "The time zone the clock shows. Changing it asks for an administrator's password."}]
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
        if (key === "autoopen") {
            // As 9.2.2 says it: "Auto-Open Items: Appearance on toot toot, Date & Time on toot toot."
            const items = (value.items || []).map(function(path) { return itemName(path) })
            return (items.length === 1 ? "Auto-Open Item: " : "Auto-Open Items: ") + items.join(", ") + "."
        }
        return ""
    }
    function itemName(path) {
        const place = files ? files.itemPlace(path) : null
        return place ? place.name + " on " + place.disk : String(path).split("/").pop()
    }
    function capture(name, key) {
        // Auto-Open Items acquires its value in its dialog.
        if (key === "autoopen") { startChoosing(name, []); return true }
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
        } else if (key === "autoopen") {
            const gone = (value.items || []).filter(function(path) { return !files || !files.openItem(path) })
            if (gone.length) return gone.map(function(path) { return "“" + String(path).split("/").pop() + "” could not be found." }).join(" ")
        }
        return ""
    }
    function startChoosing(name, items) {
        choosingFor = name
        chosenItems = items.slice(0, 32)
        chosenIndex = -1
        browse(files ? files.workspace : "")
        choosing = true
    }
    function browse(folder) {
        browsing = folder
        browsed = null
        folderEntries = files && folder ? files.folderItems(folder) : []
    }
    function addItem() {
        if (browsed && chosenItems.indexOf(browsed.path) < 0 && chosenItems.length < 32)
            chosenItems = chosenItems.concat([browsed.path])
    }
    function removeItem() {
        chosenItems = chosenItems.filter(function(path, index) { return index !== chosenIndex })
        chosenIndex = -1
    }
    // Apply keeps the items (none takes the setting out); Cancel leaves the location as it was.
    function finishChoosing(apply) {
        if (apply) locations.setSetting(choosingFor, "autoopen", chosenItems.length ? {items: chosenItems} : null)
        choosing = false
        selectedKey = "autoopen"
    }
    function switchTo(name) {
        locations.clearError()
        if (!name) { locations.setCurrent(""); note = ""; return }
        const settings = locations.settings(name)
        const problems = []
        // The items open last, once the network and the rest are set.
        const order = settingRows.filter(function(r) { return r.key !== "autoopen" })
                                 .concat(settingRows.filter(function(r) { return r.key === "autoopen" }))
        for (const row of order)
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
        visible: !panel.choosing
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
                    // 9.2.2 names the setting shown on the box's edge.
                    Rectangle {
                        visible: Boolean(parent.row)
                        x: 8; y: -7; width: valuesTitle.implicitWidth + 8; height: 14; color: "#ddd"
                        Text {
                            id: valuesTitle
                            objectName: "location-values-title"
                            x: 4; anchors.verticalCenter: parent.verticalCenter
                            text: parent.parent.row ? "Values for “" + parent.parent.row.name + "”" : ""
                            font.pixelSize: 11; font.bold: true; textFormat: Text.PlainText
                        }
                    }
                    Text {
                        objectName: "location-setting-info"
                        x: 8; y: 12; width: parent.width - 16; wrapMode: Text.Wrap; font.pixelSize: 12; textFormat: Text.PlainText
                        text: !parent.row ? "To view the current values for a setting, select it in the list.\n\n"
                                            + "To find out how to adjust a specific setting, select it and click the “Get Info” button."
                              : panel.showInfo ? parent.row.info
                              : panel.held(parent.row.key) !== undefined ? panel.describe(parent.row.key, panel.held(parent.row.key))
                              : "None. This setting acquires a value only at the time it is added to a location."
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
                                if (panel.selectedKey === "autoopen") {
                                    const held = panel.held("autoopen")
                                    panel.startChoosing(panel.edited, held && held.items ? held.items : [])
                                    return
                                }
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
    // 9.2.2's Auto-Open Items dialog: a folder to browse (its pop-up names it and the folders above it)
    // with its disk beside, Desktop, Open (a folder) and Add Item; below, the items to open, Remove,
    // Apply and Cancel. Eject is there as in 9.2.2, never available here.
    component ListBox: Rectangle {
        color: "white"; border.color: "black"
        Rectangle { x: 1; y: 1; width: parent.width - 2; height: 1; color: "#888" }
    }
    Column {
        id: chooser
        objectName: "location-auto-open"
        visible: panel.choosing
        width: 420
        spacing: 8
        readonly property var place: panel.files && panel.browsing ? panel.files.itemPlace(panel.browsing) : null
        readonly property int listWidth: 260
        Row {
            spacing: 12
            Column {
                spacing: 6
                PlatinumPopup {
                    objectName: "location-auto-open-folder"
                    x: (chooser.listWidth - width) / 2; width: 160
                    choices: (chooser.place ? chooser.place.folders : []).map(function(f) { return {name: f.name, value: f.path} })
                    current: panel.browsing
                    onChosen: (value) => panel.browse(value)
                }
                ListBox {
                    width: chooser.listWidth; height: 132
                    ListView {
                        id: browser
                        objectName: "location-auto-open-browser"
                        anchors.fill: parent; anchors.margins: 2
                        clip: true
                        model: panel.folderEntries
                        ScrollBar.vertical: PlatinumScrollBar {}
                        delegate: Rectangle {
                            id: entry
                            required property var modelData
                            required property int index
                            objectName: "location-auto-open-entry-" + index
                            width: ListView.view.width - 16; height: 18
                            color: panel.browsed && panel.browsed.path === modelData.path ? "#ccccff" : "white"
                            Text {
                                x: 6; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 8; elide: Text.ElideRight
                                text: entry.modelData.name + (entry.modelData.folder ? " ▸" : "")
                                font.pixelSize: 12; textFormat: Text.PlainText
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: panel.browsed = entry.modelData
                                // A folder opens; anything else is added.
                                onDoubleClicked: {
                                    panel.browsed = entry.modelData
                                    if (entry.modelData.folder) panel.browse(entry.modelData.path)
                                    else panel.addItem()
                                }
                            }
                        }
                    }
                }
            }
            Column {
                spacing: 6
                width: 100
                Text {
                    objectName: "location-auto-open-disk"
                    width: parent.width; elide: Text.ElideRight
                    text: "▭ " + (chooser.place ? chooser.place.disk : "")
                    font.pixelSize: 12; font.bold: true; textFormat: Text.PlainText
                }
                PlatinumButton { text: "Eject"; width: 88; height: 22; enabled: false }
                PlatinumButton {
                    objectName: "location-auto-open-desktop"; text: "Desktop"; width: 88; height: 22
                    enabled: Boolean(panel.files)
                    onClicked: panel.browse(panel.files.workspace + "/Desktop")
                }
                Rectangle { width: 88; height: 2; color: "transparent"
                    Rectangle { width: parent.width; height: 1; color: "#888" }
                    Rectangle { y: 1; width: parent.width; height: 1; color: "white" } }
                PlatinumButton {
                    objectName: "location-auto-open-open"; text: "Open"; width: 88; height: 22
                    enabled: Boolean(panel.browsed && panel.browsed.folder)
                    onClicked: panel.browse(panel.browsed.path)
                }
                PlatinumButton {
                    objectName: "location-auto-open-add"; text: "Add Item"; width: 88; height: 22
                    enabled: Boolean(panel.browsed) && panel.chosenItems.indexOf(panel.browsed.path) < 0
                    onClicked: panel.addItem()
                }
            }
        }
        Text { text: "Open these items when switching:"; font.pixelSize: 12; font.bold: true; textFormat: Text.PlainText }
        Row {
            spacing: 12
            ListBox {
                width: chooser.listWidth; height: 84
                ListView {
                    objectName: "location-auto-open-items"
                    anchors.fill: parent; anchors.margins: 2
                    clip: true
                    model: panel.chosenItems
                    ScrollBar.vertical: PlatinumScrollBar {}
                    delegate: Rectangle {
                        id: chosen
                        required property string modelData
                        required property int index
                        objectName: "location-auto-open-item-" + index
                        width: ListView.view.width - 16; height: 18
                        color: panel.chosenIndex === index ? "#ccccff" : "white"
                        Text {
                            x: 6; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 8; elide: Text.ElideRight
                            text: String(chosen.modelData).split("/").pop()
                            font.pixelSize: 12; textFormat: Text.PlainText
                        }
                        MouseArea { anchors.fill: parent; onClicked: panel.chosenIndex = chosen.index }
                    }
                }
            }
            Column {
                spacing: 6
                PlatinumButton {
                    objectName: "location-auto-open-remove"; text: "Remove"; width: 88; height: 22
                    enabled: panel.chosenIndex >= 0
                    onClicked: panel.removeItem()
                }
                PlatinumButton {
                    objectName: "location-auto-open-apply"; text: "Apply"; width: 88; height: 22
                    onClicked: panel.finishChoosing(true)
                }
                PlatinumButton {
                    objectName: "location-auto-open-cancel"; text: "Cancel"; width: 88; height: 22
                    onClicked: panel.finishChoosing(false)
                }
            }
        }
    }
}
