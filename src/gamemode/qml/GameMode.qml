import QtQuick
import QtQuick.Window
import PlatinumGameMode

// Game Mode's launcher (docs/game-mode.md): Mac OS 9 Platinum at the size of a handheld or a TV.
// The controller (or the keyboard: arrows, Return, Escape, Tab) moves a default ring over the
// games; A plays, Y opens the game's settings, L and R change shelves, Guide opens the quick menu.
Window {
    id: root
    visibility: Window.FullScreen
    visible: true
    color: "#666699"
    title: "Game Mode"
    readonly property real u: Math.max(1, Math.min(width / 960, height / 600))
    readonly property int line: Math.max(1, Math.round(u))

    // --- the shelves --------------------------------------------------------------------
    readonly property var sourceNames: ({"steam": "Steam", "steam-shortcut": "Non-Steam", "heroic": "Heroic",
                                         "lutris": "Lutris", "emulator": "Emulators", "profile": "Added by You"})
    readonly property var shelves: {
        const result = [{key: "all", title: "All Games"}]
        if (gameMode.games.some(g => g.lastPlayed > 0)) result.push({key: "recent", title: "Recent"})
        for (const key of ["steam", "steam-shortcut", "heroic", "lutris", "emulator", "profile"])
            if (gameMode.games.some(g => g.source === key)) result.push({key: key, title: sourceNames[key]})
        return result
    }
    property int shelf: 0
    readonly property var shown: {
        const key = shelves[Math.min(shelf, shelves.length - 1)].key
        if (key === "all") return gameMode.games
        if (key === "recent") return gameMode.games.filter(g => g.lastPlayed > 0).slice(0, 24)
        return gameMode.games.filter(g => g.source === key)
    }
    function changeShelf(direction) {
        shelf = (shelf + direction + shelves.length) % shelves.length
        grid.currentIndex = 0
    }

    // --- where the controller is: the grid, a game's settings, or the starting screen ---
    property string sheetFor: ""  // a game's ID while its settings are open
    property int sheetRow: 0
    readonly property var sheetGame: sheetFor !== "" ? gameMode.games.find(g => g.id === sheetFor) || null : null
    readonly property var sheetSettings: sheetFor !== "" ? gameMode.settings(sheetFor) : ({})
    property int settingsRevision: 0
    property int startingButton: 0

    function act(action) {
        if (gameMode.quickMenuOpen) { quickMenu.act(action); return }
        if (action === Controller.Menu) { gameMode.setQuickMenuOpen(true); return }
        if (gameMode.state === "playing") return  // the game has the controller
        if (gameMode.state !== "library") {
            if (action === Controller.Left || action === Controller.Right)
                startingButton = gameMode.current.launch && gameMode.current.launch.kind === "steam" ? 1 - startingButton : 0
            else if (action === Controller.Accept) startingButton === 1 ? gameMode.showSteam() : gameMode.quitGame()
            else if (action === Controller.Back) gameMode.quitGame()
            return
        }
        if (sheetFor !== "") { sheet.act(action); return }
        switch (action) {
        case Controller.Left: grid.moveCurrentIndexLeft(); break
        case Controller.Right: grid.moveCurrentIndexRight(); break
        case Controller.Up: grid.moveCurrentIndexUp(); break
        case Controller.Down: grid.moveCurrentIndexDown(); break
        case Controller.PreviousTab: changeShelf(-1); break
        case Controller.NextTab: changeShelf(1); break
        case Controller.Accept: if (grid.currentItem) gameMode.play(grid.currentItem.game.id); break
        case Controller.Options: if (grid.currentItem) { sheetFor = grid.currentItem.game.id; sheetRow = 0 } break
        }
    }

    Connections { target: gameMode.controller; function onAction(action) { root.act(action) } }
    Connections { target: gameMode; function onStateChanged() { root.startingButton = 0 } }

    Item {
        anchors.fill: parent
        focus: true
        Keys.onPressed: event => {
            const keys = {[Qt.Key_Left]: Controller.Left, [Qt.Key_Right]: Controller.Right, [Qt.Key_Up]: Controller.Up,
                          [Qt.Key_Down]: Controller.Down, [Qt.Key_Return]: Controller.Accept, [Qt.Key_Enter]: Controller.Accept,
                          [Qt.Key_Escape]: Controller.Back, [Qt.Key_Space]: Controller.Options, [Qt.Key_Tab]: Controller.NextTab,
                          [Qt.Key_Backtab]: Controller.PreviousTab, [Qt.Key_F1]: Controller.Menu}
            if (event.key in keys) { root.act(keys[event.key]); event.accepted = true }
        }
    }

    // --- the menu bar -------------------------------------------------------------------
    Rectangle {
        id: menuBar
        width: parent.width; height: 22 * root.u; color: "#ddd"
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: root.line; color: "black" }
        Text {
            x: 14 * root.u; anchors.verticalCenter: parent.verticalCenter
            text: "Game Mode"; font.family: gameMode.fontFamily; font.pixelSize: 13 * root.u; font.bold: true
        }
        Text {
            id: clock
            anchors.right: parent.right; anchors.rightMargin: 14 * root.u; anchors.verticalCenter: parent.verticalCenter
            font.family: gameMode.fontFamily; font.pixelSize: 13 * root.u
            text: (gameMode.controller.connected ? gameMode.controller.name + "      " : "") + Qt.formatTime(new Date(), "h:mm AP")
            Timer { interval: 10000; running: true; repeat: true; onTriggered: clock.text = Qt.binding(() =>
                    (gameMode.controller.connected ? gameMode.controller.name + "      " : "") + Qt.formatTime(new Date(), "h:mm AP")) }
        }
    }

    // --- the library window -------------------------------------------------------------
    BigPanel {
        id: library
        u: root.u
        x: 16 * root.u; y: menuBar.height + 12 * root.u
        width: parent.width - 32 * root.u; height: parent.height - y - 12 * root.u
        // The title bar: 9.2.2's ridged stripes either side of the window's name.
        Item {
            id: titleBar
            x: 2 * root.line; y: 2 * root.line; width: parent.width - 4 * root.line; height: 22 * root.u
            Column {
                anchors.fill: parent; anchors.margins: 4 * root.u; spacing: root.line
                Repeater {
                    model: 6
                    Rectangle { width: parent.width; height: root.line; color: index % 2 ? "white" : "#888" }
                }
            }
            Rectangle {
                anchors.centerIn: parent; width: heading.implicitWidth + 20 * root.u; height: parent.height; color: "#ddd"
                Text {
                    id: heading
                    anchors.centerIn: parent
                    text: root.shelves[Math.min(root.shelf, root.shelves.length - 1)].title + " — " + root.shown.length
                    font.family: gameMode.fontFamily; font.pixelSize: 13 * root.u; font.bold: true
                }
            }
        }
        // Folder tabs for the shelves (L and R).
        Row {
            id: tabs
            x: 12 * root.u; y: titleBar.y + titleBar.height + 8 * root.u
            spacing: 2 * root.u
            Repeater {
                model: root.shelves
                Rectangle {
                    readonly property bool current: index === root.shelf
                    width: tabLabel.implicitWidth + 24 * root.u; height: 24 * root.u
                    color: current ? "#ddd" : "#bbb"; border.color: "black"; border.width: root.line
                    Rectangle { visible: parent.current; anchors.bottom: parent.bottom; x: root.line; width: parent.width - 2 * root.line
                                height: root.line; color: "#ddd" }
                    Text {
                        id: tabLabel
                        anchors.centerIn: parent; text: modelData.title
                        font.family: gameMode.fontFamily; font.pixelSize: 12 * root.u; font.bold: parent.current
                    }
                    MouseArea { anchors.fill: parent; onClicked: { root.shelf = index; grid.currentIndex = 0 } }
                }
            }
        }
        // The shelf: a white list view with 9.2.2's inset edge.
        Rectangle {
            id: well
            x: 12 * root.u; y: tabs.y + tabs.height - root.line
            width: parent.width - 24 * root.u; height: hints.y - y - 8 * root.u
            color: "#eee"; border.color: "black"; border.width: root.line
            GridView {
                id: grid
                anchors.fill: parent; anchors.margins: 10 * root.u
                clip: true
                model: root.shown
                cellWidth: Math.floor(width / Math.max(1, Math.floor(width / (150 * root.u))))
                cellHeight: 260 * root.u
                keyNavigationEnabled: false
                highlightMoveDuration: 0
                delegate: Item {
                    id: card
                    required property var modelData
                    required property int index
                    readonly property var game: modelData
                    readonly property bool current: GridView.isCurrentItem
                    readonly property string art: game.art.portrait || game.art.header || ""
                    width: grid.cellWidth; height: grid.cellHeight
                    Rectangle {
                        id: cover
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 6 * root.u; width: 130 * root.u; height: 195 * root.u
                        color: "#333"; border.color: "black"; border.width: root.line
                        Image {
                            anchors.fill: parent; anchors.margins: root.line
                            source: card.art ? "file://" + card.art : ""
                            fillMode: card.game.art.portrait ? Image.PreserveAspectCrop : Image.PreserveAspectFit
                            asynchronous: true; sourceSize.width: width; smooth: true
                        }
                        // No art: the game's name on a Platinum label.
                        Rectangle {
                            visible: !card.art
                            anchors.fill: parent; anchors.margins: root.line; color: "#ccc"
                            Text {
                                anchors.fill: parent; anchors.margins: 10 * root.u
                                text: card.game.name; wrapMode: Text.Wrap
                                horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                font.family: gameMode.fontFamily; font.pixelSize: 15 * root.u; color: "#222"
                            }
                        }
                    }
                    // The selection: the default button's ring, thick enough to see from the sofa.
                    Rectangle {
                        visible: card.current
                        x: cover.x - 5 * root.u; y: cover.y - 5 * root.u
                        width: cover.width + 10 * root.u; height: cover.height + 10 * root.u
                        radius: 6 * root.u; color: "transparent"; border.color: "black"; border.width: 3 * root.line
                    }
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: cover.y + cover.height + 10 * root.u
                        width: Math.min(cover.width + 16 * root.u, name.implicitWidth + 10 * root.u); height: name.implicitHeight + 2 * root.u
                        color: card.current ? "black" : "transparent"
                        Text {
                            id: name
                            anchors.centerIn: parent; width: cover.width + 6 * root.u
                            text: card.game.name; elide: Text.ElideRight; horizontalAlignment: Text.AlignHCenter
                            font.family: gameMode.fontFamily; font.pixelSize: 12 * root.u
                            color: card.current ? "white" : "black"
                        }
                    }
                    // Where it comes from: the same game can be in Steam and in a folder of its own.
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: cover.y + cover.height + 30 * root.u
                        text: root.sourceNames[card.game.source] || ""
                        font.family: gameMode.fontFamily; font.pixelSize: 10 * root.u; color: "#666"
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: grid.currentIndex = card.index
                        onDoubleClicked: gameMode.play(card.game.id)
                    }
                }
            }
            Text {
                anchors.centerIn: parent; visible: grid.count === 0
                text: gameMode.loading ? "Looking for games…" : "No games here."
                font.family: gameMode.fontFamily; font.pixelSize: 16 * root.u; color: "#555"
            }
        }
        // What the buttons do, as 9.2.2 would say it.
        Row {
            id: hints
            x: 14 * root.u; y: parent.height - height - 10 * root.u
            spacing: 26 * root.u
            Repeater {
                model: [["A", "Play"], ["Y", "Settings"], ["L R", "Shelves"], ["Guide", "Quick Menu"]]
                Row {
                    spacing: 6 * root.u
                    Rectangle {
                        width: Math.max(height, key.implicitWidth + 10 * root.u); height: 20 * root.u; radius: height / 2
                        color: "#444"
                        Text { id: key; anchors.centerIn: parent; text: modelData[0]; color: "white"
                               font.family: gameMode.fontFamily; font.pixelSize: 11 * root.u; font.bold: true }
                    }
                    Text { text: modelData[1]; anchors.verticalCenter: parent.verticalCenter
                           font.family: gameMode.fontFamily; font.pixelSize: 13 * root.u }
                }
            }
        }
        BigButton {
            u: root.u
            anchors.right: parent.right; anchors.rightMargin: 14 * root.u; anchors.verticalCenter: hints.verticalCenter
            text: "Return to Desktop"
            onClicked: gameMode.returnToDesktop()
        }
    }

    // --- an alert: why the last game didn't start, or a store that couldn't be read ---------
    BigPanel {
        id: alert
        u: root.u
        visible: gameMode.state === "library" && gameMode.message !== "" && !dismissed
        property bool dismissed: false
        Connections { target: gameMode; function onStateChanged() { alert.dismissed = false } }
        anchors.centerIn: parent; width: 420 * root.u; height: alertText.implicitHeight + 80 * root.u
        Text {
            id: alertText
            x: 20 * root.u; y: 20 * root.u; width: parent.width - 40 * root.u; wrapMode: Text.Wrap
            text: gameMode.message; font.family: gameMode.fontFamily; font.pixelSize: 14 * root.u
        }
        BigButton { u: root.u; selected: true; text: "OK"; anchors.right: parent.right; anchors.bottom: parent.bottom
                    anchors.margins: 14 * root.u; onClicked: alert.dismissed = true }
    }

    // --- a game's settings (Y) ---------------------------------------------------------
    BigPanel {
        id: sheet
        u: root.u
        visible: root.sheetGame !== null
        anchors.centerIn: parent; width: 560 * root.u; height: 400 * root.u
        readonly property var settings: { root.settingsRevision; return root.sheetFor !== "" ? gameMode.settings(root.sheetFor) : ({}) }
        function set(key, value) { gameMode.setSetting(root.sheetFor, key, value); root.settingsRevision++ }
        readonly property int rows: 6  // Play, four settings, Done
        function act(action) {
            if (action === Controller.Back) { root.sheetFor = ""; return }
            if (action === Controller.Up) root.sheetRow = (root.sheetRow + rows - 1) % rows
            else if (action === Controller.Down) root.sheetRow = (root.sheetRow + 1) % rows
            else if (action === Controller.Left || action === Controller.Right) {
                const direction = action === Controller.Left ? -1 : 1
                const row = [null, fpsRow, scaleRow, renderRow, powerRow, null][root.sheetRow]
                if (row) row.move(direction)
            } else if (action === Controller.Accept) {
                if (root.sheetRow === 0) { const id = root.sheetFor; root.sheetFor = ""; gameMode.play(id) }
                else if (root.sheetRow === 5) root.sheetFor = ""
                else if (root.sheetRow === 4) powerRow.move(1)
            }
        }
        Text {
            x: 20 * root.u; y: 16 * root.u; width: parent.width - 40 * root.u; elide: Text.ElideRight
            text: root.sheetGame ? root.sheetGame.name : ""
            font.family: gameMode.fontFamily; font.pixelSize: 18 * root.u; font.bold: true
        }
        Column {
            x: 20 * root.u; y: 56 * root.u; width: parent.width - 40 * root.u; spacing: 6 * root.u
            BigButton { u: root.u; text: "Play"; selected: root.sheetRow === 0
                        onClicked: { const id = root.sheetFor; root.sheetFor = ""; gameMode.play(id) } }
            Item { width: 1; height: 6 * root.u }
            BigChoice {
                id: fpsRow; u: root.u; width: parent.width; label: "Frame rate"; selected: root.sheetRow === 1
                choices: [{text: "Unlimited", value: 0}, {text: "30 per second", value: 30}, {text: "40 per second", value: 40},
                          {text: "45 per second", value: 45}, {text: "60 per second", value: 60}]
                value: sheet.settings.fps; onChanged: v => sheet.set("fps", v)
            }
            BigChoice {
                id: scaleRow; u: root.u; width: parent.width; label: "Upscaling"; selected: root.sheetRow === 2
                choices: [{text: "Off", value: "off"}, {text: "AMD FSR", value: "fsr"}, {text: "NVIDIA NIS", value: "nis"},
                          {text: "Smooth", value: "linear"}, {text: "Sharp pixels", value: "pixel"}]
                value: sheet.settings.upscaler; onChanged: v => sheet.set("upscaler", v)
            }
            BigChoice {
                id: renderRow; u: root.u; width: parent.width; label: "Game resolution"; selected: root.sheetRow === 3
                choices: [{text: "The screen's", value: ""}, {text: "1280 × 720", value: "1280x720"},
                          {text: "1280 × 800", value: "1280x800"}, {text: "1600 × 900", value: "1600x900"},
                          {text: "1920 × 1080", value: "1920x1080"}, {text: "1920 × 1200", value: "1920x1200"}]
                value: sheet.settings.render; onChanged: v => sheet.set("render", v)
            }
            BigChoice {
                id: powerRow; u: root.u; width: parent.width; label: "Performance mode"; selected: root.sheetRow === 4
                choices: [{text: "On", value: true}, {text: "Off", value: false}]
                value: sheet.settings.performance; onChanged: v => sheet.set("performance", v)
            }
        }
        BigButton { u: root.u; text: "Done"; selected: root.sheetRow === 5
                    anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: 16 * root.u
                    onClicked: root.sheetFor = "" }
    }

    // --- starting (and stopping) a game -------------------------------------------------
    Rectangle {
        anchors.fill: parent
        visible: gameMode.state === "starting" || gameMode.state === "stopping" || gameMode.state === "leaving"
        color: "#666699"
        BigPanel {
            u: root.u
            anchors.centerIn: parent; width: 460 * root.u; height: 170 * root.u
            Text {
                x: 20 * root.u; y: 20 * root.u; width: parent.width - 40 * root.u; elide: Text.ElideRight
                font.family: gameMode.fontFamily; font.pixelSize: 15 * root.u
                text: gameMode.state === "leaving" ? "Returning to the desktop…"
                      : gameMode.state === "stopping" ? "Quitting " + (gameMode.current.name || "the game") + "…"
                      : "Starting " + (gameMode.current.name || "the game") + "…"
            }
            // 9.2.2's indeterminate progress bar: the moving barber pole.
            Rectangle {
                id: pole
                x: 20 * root.u; y: 56 * root.u; width: parent.width - 40 * root.u; height: 14 * root.u
                color: "#ccccff"; border.color: "black"; border.width: root.line; clip: true
                property real phase: 0
                NumberAnimation on phase { from: 0; to: 1; duration: 900; loops: Animation.Infinite; running: pole.visible }
                Row {
                    x: -pole.phase * 24 * root.u; y: root.line
                    Repeater {
                        model: Math.ceil(pole.width / (24 * root.u)) + 2
                        Rectangle { width: 12 * root.u; height: pole.height - 2 * root.line; color: "#6666cc"; antialiasing: true
                                    transform: Matrix4x4 { matrix: Qt.matrix4x4(1, 0.8, 0, 12 * root.u, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) } }
                    }
                }
            }
            Row {
                visible: gameMode.state === "starting"
                anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: 16 * root.u
                spacing: 14 * root.u
                BigButton { u: root.u; text: "Cancel"; selected: root.startingButton === 0; onClicked: gameMode.quitGame() }
                BigButton { u: root.u; text: "Show Steam"; selected: root.startingButton === 1
                            visible: !!(gameMode.current.launch && gameMode.current.launch.kind === "steam")
                            onClicked: gameMode.showSteam() }
            }
        }
    }

    QuickMenu { id: quickMenu; u: root.u }

    Component.onCompleted: gameMode.registerWindows(root, quickMenu)
}
