import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Add a Game to Game Mode (docs/game-mode.md): Game Mode finds Steam, Heroic, Lutris and emulator
// games by itself; any other game is added here. Play opens Game Mode and starts it: the
// applications close as for Restart Desktop, and come back when Game Mode ends.
ShellDialog {
    id: game
    objectName: "game-mode-window"
    title: "Add a Game to Game Mode"
    width: Math.min(520, placementRect.width)
    property var profiles: ({})
    property var choices: []
    property string profileId: ""
    property var resources: ({})
    property var last: ({})
    readonly property var kinds: ["program", "steam", "wine"]
    readonly property var rates: [30, 40, 60, 0]
    readonly property var filters: ["off", "fsr", "nis", "linear"]
    signal launchRequested(string id)

    function gigabytes(mib) {
        return mib === undefined || mib === null ? "?" : (mib / 1024).toFixed(1) + " GB"
    }
    function selectProfile(index) {
        profileId = index > 0 ? choices[index].id : ""
        const p = profiles[profileId] || {}
        nameField.text = p.name || ""
        kind.currentIndex = Math.max(0, kinds.indexOf(p.kind))
        executable.text = p.executable || ""
        argumentsField.text = (p.arguments || []).join("\n")
        prefix.text = p.wineprefix || ""
        render.text = p.render || ""
        rate.currentIndex = Math.max(0, rates.indexOf(p.fps === undefined ? 30 : p.fps))
        scaling.currentIndex = Math.max(0, filters.indexOf(p.upscaler))
        performance.checked = p.performance !== false
        feral.checked = p.gamemode === true
        vrr.checked = p.vrr === true
        hdr.checked = p.hdr === true
        overlay.checked = p.overlay === true
        status.text = ""
    }
    function refresh(selected) {
        profiles = sessionManager.gameProfiles()
        const saved = Object.keys(profiles).map(id => ({id: id, name: profiles[id].name}))
        saved.sort((a, b) => String(a.name).localeCompare(String(b.name)))
        choices = [{id: "", name: "New Game"}].concat(saved)
        selection.currentIndex = Math.max(0, choices.findIndex(entry => entry.id === selected))
        selectProfile(selection.currentIndex)
        resources = sessionManager.gameModeResources()
        last = sessionManager.lastGame()
    }
    function save() {
        const resolution = render.text.trim()
        if (resolution && !/^[1-9][0-9]{2,3}x[1-9][0-9]{2,3}$/.test(resolution)) {
            status.text = "Enter a game resolution such as 1280x720, or leave it empty for the screen's."
            return ""
        }
        const id = sessionManager.saveGameProfile(profileId, {
            name: nameField.text.trim(), kind: kinds[kind.currentIndex], executable: executable.text.trim(),
            arguments: argumentsField.text.split("\n").filter(value => value.length > 0),
            wineprefix: prefix.text.trim(), render: resolution, fps: rates[rate.currentIndex],
            upscaler: filters[scaling.currentIndex], performance: performance.checked, gamemode: feral.checked,
            vrr: vrr.checked, hdr: hdr.checked, overlay: overlay.checked
        })
        if (id.length === 0) {
            status.text = "The game could not be saved."
            return ""
        }
        refresh(id)
        status.text = "Saved."
        return id
    }
    onOpened: refresh(profileId)

    contentItem: ScrollView {
        implicitHeight: Math.min(fields.implicitHeight, Math.max(160, game.placementRect.height - 115))
        contentWidth: availableWidth
        clip: true
        ColumnLayout {
            id: fields
            width: parent ? parent.width : game.availableWidth
            spacing: 8
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 10
                rowSpacing: 7
                Label { text: "Game:" }
                ComboBox {
                    id: selection
                    objectName: "game-profile-selection"
                    Layout.fillWidth: true
                    model: game.choices
                    textRole: "name"
                    onActivated: index => game.selectProfile(index)
                }
                Label { text: "Name:" }
                TextField { id: nameField; objectName: "game-name"; Layout.fillWidth: true; maximumLength: 100 }
                Label { text: "Runs with:" }
                ComboBox { id: kind; objectName: "game-kind"; Layout.preferredWidth: 230; model: ["Its own program", "Steam", "Wine"] }
                Label { text: kind.currentIndex === 1 ? "Steam App ID:" : kind.currentIndex === 2 ? "Windows program:" : "Program:" }
                TextField {
                    id: executable
                    objectName: "game-executable"
                    Layout.fillWidth: true
                    maximumLength: 4096
                    placeholderText: kind.currentIndex === 1 ? "The number in its store page's address"
                        : kind.currentIndex === 2 ? "~/Games/Game/game.exe" : "~/Games/game, or a command"
                }
                Label { text: "Wine prefix:"; visible: kind.currentIndex === 2 }
                TextField {
                    id: prefix; visible: kind.currentIndex === 2; Layout.fillWidth: true; maximumLength: 4096
                    placeholderText: "Wine's own (~/.wine)"
                }
                Label { text: "Arguments:"; Layout.alignment: Qt.AlignTop }
                TextArea {
                    id: argumentsField
                    objectName: "game-arguments"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 48
                    placeholderText: "One per line"
                    wrapMode: TextEdit.WrapAnywhere
                    property bool ownsReturn: true
                }
                Label { text: "Game resolution:" }
                TextField { id: render; objectName: "game-render"; Layout.preferredWidth: 230; placeholderText: "The screen's"; maximumLength: 9 }
                Label { text: "Frame rate:" }
                ComboBox { id: rate; objectName: "game-rate"; Layout.preferredWidth: 230; model: ["30 FPS", "40 FPS (120 Hz screens)", "60 FPS", "Unlimited"] }
                Label { text: "Upscaling:" }
                ComboBox { id: scaling; objectName: "game-scaling"; Layout.preferredWidth: 230; model: ["Off", "AMD FSR", "NVIDIA NIS", "Smooth"] }
            }
            GridLayout {
                columns: 2
                columnSpacing: 14
                PlatinumCheckBox { id: performance; objectName: "game-performance"; text: "Performance power mode" }  // On unless turned off (selectProfile)
                PlatinumCheckBox { id: feral; text: "Feral GameMode" }
                PlatinumCheckBox { id: vrr; text: "Variable refresh" }
                PlatinumCheckBox { id: hdr; text: "HDR" }
                PlatinumCheckBox { id: overlay; text: "Performance overlay" }
            }
            Label {
                objectName: "game-resources"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                text: "Memory free now: " + game.gigabytes(game.resources.availableMiB) + " of "
                      + game.gigabytes(game.resources.totalMiB) + ". Closing the desktop and its applications frees about "
                      + game.gigabytes(game.resources.desktopMiB) + "."
                      + (game.resources.gpuMemoryMiB ? " Graphics memory: " + game.gigabytes(game.resources.gpuMemoryMiB)
                         + (game.resources.gpuSharedMiB ? ", plus " + game.gigabytes(game.resources.gpuSharedMiB) + " shared." : ".") : "")
            }
            Label {
                objectName: "game-last"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                visible: text.length > 0
                text: !game.last.profile ? ""
                      : game.last.error ? "Last time, " + game.last.profile + " did not start: " + game.last.error
                      : "Last game: " + game.last.profile + ", " + game.last.minutes + " minutes"
                        + (game.last.memoryFreedMiB > 0 ? "; " + game.gigabytes(game.last.memoryFreedMiB) + " more free memory than on the desktop." : ".")
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: "Steam, Heroic, Lutris and emulator games are in Game Mode already. Your applications close "
                      + "first, and any can ask you to save; they open again when you return to the desktop. In Game "
                      + "Mode, the Guide button or Command-Option-Escape opens the quick menu."
            }
            Label { id: status; objectName: "game-status"; visible: text.length > 0; textFormat: Text.PlainText }
        }
    }
    footer: Item {
        implicitHeight: 60
        PlatinumButton {
            anchors.left: parent.left; anchors.leftMargin: 16; anchors.verticalCenter: parent.verticalCenter
            text: "Delete"
            visible: game.profileId.length > 0
            onClicked: { game.sessionManager.deleteGameProfile(game.profileId); game.refresh("") }
        }
        Row {
            anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter; spacing: 12
            PlatinumButton { text: "Cancel"; onClicked: game.reject() }
            PlatinumButton { text: "Save"; enabled: nameField.text.trim().length > 0; onClicked: game.save() }
            PlatinumButton {
                text: "Play"
                objectName: "game-mode-launch"
                defaultAction: true
                enabled: nameField.text.trim().length > 0 && executable.text.trim().length > 0
                onClicked: {
                    const id = game.save()
                    if (id.length > 0) {
                        game.releaseInput()
                        game.close()
                        game.launchRequested(id)
                    }
                }
            }
        }
    }
}
