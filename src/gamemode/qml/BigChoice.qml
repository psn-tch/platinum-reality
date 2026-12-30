import QtQuick

// A setting the controller changes with left and right: its name, then ◀ value ▶ in a field.
// Choices are [{text, value}]; a slider is the same with `range` set (0–100 by `step`).
Item {
    id: row
    property real u: 2
    property string label: ""
    property var choices: []
    property var value
    property bool range: false
    property int step: 10
    property bool selected: false
    signal changed(var value)
    readonly property int line: Math.max(1, Math.round(u))
    readonly property int index: { for (let i = 0; i < choices.length; ++i) if (choices[i].value === value) return i; return -1 }
    implicitHeight: 34 * u
    function move(direction) {
        if (range) changed(Math.max(0, Math.min(100, Number(value) + direction * step)))
        else if (choices.length) changed(choices[(Math.max(0, index) + direction + choices.length) % choices.length].value)
    }
    Rectangle {
        anchors.fill: parent; color: row.selected ? "#ccccff" : "transparent"
        border.color: row.selected ? "black" : "transparent"; border.width: row.line
    }
    Text {
        x: 10 * row.u; anchors.verticalCenter: parent.verticalCenter
        text: row.label; font.family: gameMode.fontFamily; font.pixelSize: 13 * row.u; color: "#111"
    }
    Row {
        anchors.right: parent.right; anchors.rightMargin: 10 * row.u; anchors.verticalCenter: parent.verticalCenter
        spacing: 8 * row.u
        Text { text: "◀"; font.pixelSize: 11 * row.u; color: row.selected ? "#111" : "#888"; anchors.verticalCenter: parent.verticalCenter
               MouseArea { anchors.fill: parent; anchors.margins: -6 * row.u; onClicked: row.move(-1) } }
        // The value, in a white field with 9.2.2's inset edge (#777 above and left, white below and right).
        Rectangle {
            width: 150 * row.u; height: 24 * row.u; color: "white"
            border.color: "#777"; border.width: row.line
            Rectangle {
                visible: row.range
                x: 3 * row.u; y: 3 * row.u; height: parent.height - 6 * row.u
                width: Math.max(0, (parent.width - 6 * row.u) * Number(row.value) / 100)
                color: "#666"
            }
            Text {
                anchors.centerIn: parent; visible: !row.range
                text: row.index >= 0 ? row.choices[row.index].text : String(row.value)
                font.family: gameMode.fontFamily; font.pixelSize: 12 * row.u; color: "#111"
            }
        }
        Text { text: "▶"; font.pixelSize: 11 * row.u; color: row.selected ? "#111" : "#888"; anchors.verticalCenter: parent.verticalCenter
               MouseArea { anchors.fill: parent; anchors.margins: -6 * row.u; onClicked: row.move(1) } }
    }
}
