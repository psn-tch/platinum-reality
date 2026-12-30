import QtQuick
import QtQuick.Window
import PlatinumGameMode

// The quick menu (Guide, View + Menu, or Command-Option-Escape): a Platinum panel down the right
// of the screen, over the game. Gamescope draws it as an overlay (STEAM_OVERLAY) and gives it the
// keyboard while it's open; the game waits, frozen, until it closes. As Steam's own overlay, it
// stays mapped and is shown and hidden by its opacity (_NET_WM_WINDOW_OPACITY): Gamescope
// repaints its overlay plane when that changes, not when an overlay is mapped.
Window {
    id: menu
    property real u: 2
    readonly property int line: Math.max(1, Math.round(u))
    readonly property bool playing: gameMode.state !== "library"
    readonly property bool open: gameMode.quickMenuOpen
    visible: true
    opacity: open ? 1 : 0
    flags: Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    color: "transparent"
    width: Screen.width; height: Screen.height
    property int row: 0
    onOpenChanged: if (open) { row = 0; requestActivate() }

    readonly property var current: gameMode.current
    readonly property var gameSettings: { revision; return playing && current.id ? gameMode.settings(current.id) : ({}) }
    property int revision: 0
    function setGame(key, value) { gameMode.setSetting(current.id, key, value); revision++ }

    // The rows, in order; each is an item with move(direction) and/or activate().
    readonly property var rows: [resume, volume, brightness, fps, scaling, power, sleepRow, quitRow, desktopRow]
        .filter(r => r.visible)
    function act(action) {
        if (action === Controller.Back || action === Controller.Menu) { gameMode.setQuickMenuOpen(false); return }
        const item = rows[Math.min(row, rows.length - 1)]
        if (action === Controller.Up) row = (row + rows.length - 1) % rows.length
        else if (action === Controller.Down) row = (row + 1) % rows.length
        else if ((action === Controller.Left || action === Controller.Right) && item.move)
            item.move(action === Controller.Left ? -1 : 1)
        else if (action === Controller.Accept && item.activate) item.activate()
    }
    function isRow(item) { return rows[Math.min(row, rows.length - 1)] === item }

    Item {
        anchors.fill: parent
        focus: true
        Keys.onPressed: event => {
            const keys = {[Qt.Key_Left]: Controller.Left, [Qt.Key_Right]: Controller.Right, [Qt.Key_Up]: Controller.Up,
                          [Qt.Key_Down]: Controller.Down, [Qt.Key_Return]: Controller.Accept, [Qt.Key_Enter]: Controller.Accept,
                          [Qt.Key_Escape]: Controller.Back, [Qt.Key_F1]: Controller.Menu}
            if (event.key in keys) { menu.act(keys[event.key]); event.accepted = true }
        }
        MouseArea { anchors.fill: parent; onClicked: gameMode.setQuickMenuOpen(false) }
    }
    // The game behind is dimmed, as a modal dialog dims nothing in 9.2.2 but a TV needs it.
    Rectangle { anchors.fill: parent; color: "black"; opacity: 0.35 }

    BigPanel {
        u: menu.u
        anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom
        anchors.margins: 12 * menu.u
        width: 430 * menu.u
        MouseArea { anchors.fill: parent }  // clicks on the panel don't close it
        Text {
            x: 18 * menu.u; y: 14 * menu.u; width: parent.width - 36 * menu.u; elide: Text.ElideRight
            text: menu.playing ? (menu.current.name || "Game") : "Game Mode"
            font.family: gameMode.fontFamily; font.pixelSize: 17 * menu.u; font.bold: true
        }
        Text {
            x: 18 * menu.u; y: 38 * menu.u; visible: menu.playing
            text: "Paused"; font.family: gameMode.fontFamily; font.pixelSize: 12 * menu.u; color: "#555"
        }
        Column {
            x: 12 * menu.u; y: 66 * menu.u; width: parent.width - 24 * menu.u; spacing: 4 * menu.u
            BigButton {
                id: resume; u: menu.u; text: menu.playing ? "Resume" : "Close"; selected: menu.isRow(resume)
                function activate() { gameMode.setQuickMenuOpen(false) }
                onClicked: activate()
            }
            Item { width: 1; height: 8 * menu.u }
            BigChoice { id: volume; u: menu.u; width: parent.width; label: "Volume"; range: true; step: 5
                        visible: gameMode.volume >= 0; value: gameMode.volume; selected: menu.isRow(volume)
                        onChanged: v => gameMode.setVolume(v) }
            BigChoice { id: brightness; u: menu.u; width: parent.width; label: "Brightness"; range: true; step: 5
                        visible: gameMode.hasBrightness && gameMode.brightness >= 0; value: gameMode.brightness
                        selected: menu.isRow(brightness); onChanged: v => gameMode.setBrightness(v) }
            BigChoice { id: fps; u: menu.u; width: parent.width; label: "Frame rate"; visible: menu.playing
                        selected: menu.isRow(fps); value: menu.gameSettings.fps; onChanged: v => menu.setGame("fps", v)
                        choices: [{text: "Unlimited", value: 0}, {text: "30", value: 30}, {text: "40", value: 40},
                                  {text: "45", value: 45}, {text: "60", value: 60}] }
            BigChoice { id: scaling; u: menu.u; width: parent.width; label: "Upscaling"; visible: menu.playing
                        selected: menu.isRow(scaling); value: menu.gameSettings.upscaler
                        onChanged: v => menu.setGame("upscaler", v)
                        choices: [{text: "Off", value: "off"}, {text: "AMD FSR", value: "fsr"}, {text: "NVIDIA NIS", value: "nis"},
                                  {text: "Smooth", value: "linear"}, {text: "Sharp pixels", value: "pixel"}] }
            BigChoice { id: power; u: menu.u; width: parent.width; label: "Power"; visible: gameMode.powerProfiles.length > 0
                        selected: menu.isRow(power); value: gameMode.powerProfile
                        onChanged: v => gameMode.setPowerProfile(v)
                        choices: gameMode.powerChoices }
            Item { width: 1; height: 8 * menu.u }
            BigButton { id: sleepRow; u: menu.u; text: "Sleep"; selected: menu.isRow(sleepRow)
                        function activate() { gameMode.sleep() } onClicked: activate() }
            BigButton { id: quitRow; u: menu.u; text: "Quit Game"; visible: menu.playing; selected: menu.isRow(quitRow)
                        function activate() { gameMode.quitGame() } onClicked: activate() }
            BigButton { id: desktopRow; u: menu.u; text: "Return to Desktop"; selected: menu.isRow(desktopRow)
                        function activate() { gameMode.setQuickMenuOpen(false); gameMode.returnToDesktop() }
                        onClicked: activate() }
        }
    }
}
